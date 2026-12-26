#include "conformance/SigParse.h"

#include "property/Corpus.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <format>
#include <optional>
#include <stdexcept>

namespace faustlens::test {
namespace {

// Use reference operator precedence, including delay @ at level 8.
struct InfixOp {
    std::string_view Name;
    int Priority;
};
constexpr InfixOp Infix[] = {
    {">>>", 6}, {"<<", 6}, {">>", 6}, {">=", 5}, {"<=", 5}, {"==", 4}, {"!=", 4}, {"*", 8}, {"/", 8},
    {"%", 8},   {"@", 8},  {"+", 7},  {"-", 7},  {">", 5},  {"<", 5},  {"&", 3},  {"^", 2}, {"|", 1},
};

// Throw a runtime_error at the first thing that does not parse.
struct Parser {
    std::string_view S;
    size_t At = 0;

    static SigTerm Op(std::string_view name, std::vector<SigTerm> args) {
        return {.Kind = SigTerm::Kind::Op, .Text = std::string(name), .Args = std::move(args)};
    }
    // Represent single outputs and letrec bodies as lists too.
    static SigTerm AsList(SigTerm t) { return t.Kind == SigTerm::Kind::List ? t : SigTerm{.Kind = SigTerm::Kind::List, .Args = {t}}; }

    SigTerm Statement() {
        SigTerm out = Expr();
        Expect(';');
        if (At != S.size()) Fail("trailing text");
        return out;
    }

    [[noreturn]] void Fail(std::string_view what) const { throw std::runtime_error(std::format("{} at offset {}", what, At)); }

    void Space() { At = std::min(S.size(), S.find_first_not_of(" \t", At)); }
    bool Peek(char c) const { return At < S.size() && S[At] == c; }
    bool Eat(char c) {
        if (!Peek(c)) return false;
        ++At;
        return true;
    }
    void Expect(char c) {
        Space();
        if (!Eat(c)) Fail(std::format("expected `{}`", c));
    }
    // Take the text up to this character, and the character.
    std::string_view Until(char c) {
        const size_t begin = At, end = S.find(c, At);
        if (end == std::string_view::npos) Fail(std::format("expected `{}`", c));
        At = end + 1;
        return S.substr(begin, end - begin);
    }

    // Match operators longest-first after operands.
    const InfixOp *PeekInfix() const {
        const InfixOp *best = nullptr;
        for (const InfixOp &op : Infix)
            if (S.substr(At).starts_with(op.Name) && (!best || op.Name.size() > best->Name.size())) best = &op;
        return best;
    }

    SigTerm Expr(int min_priority = 1) {
        SigTerm out = Primary();
        while (Eat('\'')) out = Op("'", {out});
        for (;;) {
            Space();
            const InfixOp *op = PeekInfix();
            if (!op || op->Priority < min_priority) return out;
            At += op->Name.size();
            out = Op(op->Name, {out, Expr(op->Priority + 1)});
        }
    }

    SigTerm Number() {
        const char *begin = S.data() + At;
        char *end = nullptr;
        const double value = std::strtod(begin, &end);
        if (end == begin) Fail("expected a number");
        At += size_t(end - begin);
        // Determine real literals from decimal points or exponents.
        if (std::string_view(begin, size_t(end - begin)).find_first_of(".eE") != std::string_view::npos) return {.Kind = SigTerm::Kind::Real, .D = value};
        return {.Kind = SigTerm::Kind::Int, .I = std::strtoll(begin, nullptr, 10)};
    }

    // Read through the closing parenthesis after consuming the opening one.
    std::vector<SigTerm> Operands() {
        std::vector<SigTerm> out;
        Space();
        if (Eat(')')) return out;
        do out.push_back(Expr());
        while (Eat(','));
        Expect(')');
        return out;
    }

    SigTerm LetRec() {
        SigTerm var = Primary();
        if (var.Kind != SigTerm::Kind::RecVar) Fail("expected a `W` variable");
        Expect('=');
        SigTerm body = AsList(Expr());
        Expect(')');
        return Op("letrec", {var, body});
    }

    SigTerm Primary() {
        Space();
        if (Eat('(')) {
            std::vector<SigTerm> list = Operands();
            return list.size() == 1 ? list[0] : SigTerm{.Kind = SigTerm::Kind::List, .Args = std::move(list)};
        }
        if (Eat('"')) return {.Kind = SigTerm::Kind::String, .Text = std::string(Until('"'))};

        const auto ident = [](char c) { return std::isalnum(uint8_t(c)) || c == '_'; };
        const size_t begin = At;
        if (At == S.size() || !ident(S[At]) || std::isdigit(uint8_t(S[At]))) return Number();
        while (At < S.size() && ident(S[At])) ++At;
        const std::string_view word = S.substr(begin, At - begin);

        if (word == "waveform" && Eat('{')) {
            Until('}');
            return {.Kind = SigTerm::Kind::Waveform};
        }
        if (word == "IN" && Eat('[')) {
            const int64_t channel = Number().I;
            Expect(']');
            return {.Kind = SigTerm::Kind::Input, .I = channel};
        }
        if (Eat('(')) return word == "letrec" ? LetRec() : Op(word, Operands());

        const auto numbered = [&](std::string_view prefix) -> std::optional<int64_t> {
            if (!word.starts_with(prefix) || word.size() == prefix.size() || word.find_first_not_of("0123456789", prefix.size()) != std::string_view::npos)
                return {};
            return std::strtoll(word.data() + prefix.size(), nullptr, 10);
        };
        if (const auto id = numbered("ID_")) return {.Kind = SigTerm::Kind::Id, .I = *id};
        if (const auto variable = numbered("W")) return {.Kind = SigTerm::Kind::RecVar, .I = *variable};
        return {.Kind = SigTerm::Kind::Name, .Text = std::string(word)};
    }
};

} // namespace

std::expected<SigFile, std::string> ParseSig(std::string_view text) {
    SigFile out;
    int64_t size = -1;
    std::string why;
    const auto read = [&](std::string_view line) {
        const size_t eq = std::min(line.size(), line.find('='));
        const std::string_view name = Trim(line.substr(0, eq));
        Parser value{line.substr(std::min(line.size(), eq + 1))};
        if (name == "// Size") size = value.Primary().I;
        else if (name == "SIG") out.Outputs = Parser::AsList(value.Statement());
        // Require dense ids in dependency order.
        else if (name == std::format("ID_{}", out.Defs.size())) out.Defs.push_back(value.Statement());
        else value.Fail("expected `SIG = ` or the next `ID_n = `");
    };
    ForEachLine(text, [&](std::string_view raw) {
        const std::string_view line = Trim(raw);
        try {
            if (!line.empty()) read(line);
        } catch (const std::runtime_error &e) { why = std::format("{} in `{}`", e.what(), line); }
        return why.empty();
    });
    if (!why.empty()) return std::unexpected(why);
    // Cross-check the reference node count for omitted nodes.
    if (size != int64_t(out.Defs.size())) return std::unexpected(std::format("header says {} nodes, read {}", size, out.Defs.size()));
    if (out.Outputs.Kind != SigTerm::Kind::List) return std::unexpected("no `SIG = (...)` line");
    return out;
}

std::string PrintSigTerm(const SigTerm &t) {
    switch (t.Kind) {
        case SigTerm::Kind::Id: return std::format("ID_{}", t.I);
        case SigTerm::Kind::RecVar: return std::format("W{}", t.I);
        case SigTerm::Kind::Input: return std::format("IN[{}]", t.I);
        case SigTerm::Kind::Int: return std::to_string(t.I);
        case SigTerm::Kind::Real: return std::to_string(t.D);
        case SigTerm::Kind::Waveform: return "waveform";
        case SigTerm::Kind::Name: return t.Text;
        case SigTerm::Kind::String: return "\"" + t.Text + "\"";
        case SigTerm::Kind::List:
        case SigTerm::Kind::Op: {
            std::string out = t.Text + "(";
            for (size_t i = 0; i < t.Args.size(); ++i) out += (i ? ", " : "") + PrintSigTerm(t.Args[i]);
            return out + ")";
        }
    }
    return "?";
}

} // namespace faustlens::test
