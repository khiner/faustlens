#include "query/Definition.h"

#include "syntax/Edit.h"
#include "syntax/Parser.h"

#include <algorithm>
#include <format>
#include <map>
#include <optional>
#include <ranges>
#include <span>

namespace faustlens {
namespace {

using Found = std::expected<Place, const char *>;
using Names = std::map<std::string, std::string, std::less<>>; // The first to give a name is the nearest, and keeps it.

constexpr const char *Nothing = "nothing defines this name";
constexpr const char *Parameter = "this is a parameter, which each call supplies";
constexpr const char *Evaluated = "only evaluation can tell what this names";
constexpr const char *Patterns = "this is defined by patterns, which have no single diagram";

struct Resolver {
    Session &S;
    // Bound the definitions followed to reach one member, because an environment can be defined by itself.
    int Steps = 64;
    std::vector<const ParsedFile *> Searched;
    // Text that is written for a place, where the names that the text does not bind are looked up.
    const ParsedFile *Typed = nullptr;
    Place Around;
    // List only what a file defines itself: not what it imports, and not the libraries that it names.
    bool Own = false;

    const Node &Value(const ParsedFile &f, RefId r) const { return S.Terms.Get(f.Refs.Refs[r].ValueId); }
    Kind KindOf(const ParsedFile &f, RefId r) const { return S.Terms.KindOf(f.Refs.Refs[r].ValueId); }
    std::optional<std::string> Target(const ParsedFile &f, RefId r) const {
        return S.Resolve(std::string(StripQuotes(S.Terms.Lexeme(f.Refs.Refs[r].ValueId))), f.Path);
    }

    bool Binds(const ParsedFile &f, RefId pattern, StrId name) const {
        const Kind kind = KindOf(f, pattern);
        if (kind == Kind::Ident || kind == Kind::Str) return Value(f, pattern).Payload == name;
        return std::ranges::any_of(f.Refs.Children(pattern), [&](RefId r) { return Binds(f, r, name); });
    }

    // Return the body these statements give the name, or nullopt when none defines it.
    std::optional<Found> Among(const ParsedFile &f, std::span<const RefId> statements, StrId name) const {
        std::vector<RefId> clauses;
        for (const RefId r : statements) {
            const Node &v = Value(f, r);
            const bool admitted = v.Aux == 0 || (v.Aux & Double) != 0;
            if (KindOf(f, r) == Kind::Definition && v.Payload == name && admitted) clauses.append_range(f.Refs.Children(r));
        }
        if (clauses.empty()) return std::nullopt;
        const auto parts = f.Refs.Children(clauses.front());
        if (clauses.size() > 1) return std::unexpected(parts.size() > 1 ? Patterns : "this is defined more than once");
        if (!ParamsOf(S.Terms, f.Refs.Refs[clauses.front()].ValueId)) return std::unexpected(Patterns);
        return Place{&f, parts.back()};
    }

    // Statements win over imports, and a later import over an earlier one.
    std::optional<Found> InStatements(const ParsedFile &f, std::span<const RefId> statements, StrId name) {
        if (auto own = Among(f, statements, name)) return own;
        for (const RefId r : statements | std::views::reverse)
            if (KindOf(f, r) == Kind::Import)
                if (const auto target = Target(f, r))
                    if (auto found = InFile(*target, name)) return found;
        return std::nullopt;
    }
    std::optional<Found> InFile(const std::string &path, StrId name) {
        const ParsedFile &f = S.TermsOf(path);
        if (f.Refs.Refs.empty() || std::ranges::contains(Searched, &f)) return std::nullopt;
        Searched.push_back(&f);
        return InStatements(f, f.Refs.Children(f.Refs.Root()), name);
    }
    Found InTarget(Place reference, StrId name) {
        const auto path = Target(*reference.File, reference.Ref);
        if (!path) return std::unexpected("this file cannot be found");
        Searched.clear();
        return InFile(*path, name).value_or(std::unexpected(Nothing));
    }

    // Look the name up from this expression outwards, or from around it: as text written in its place does.
    Found Lookup(Place from, StrId name, bool around = false) {
        const ParsedFile &f = *from.File;
        const auto path = f.Refs.PathTo(from.Ref);
        RefId child = around ? from.Ref : NoRef;
        for (const RefId at : std::span(path).first(path.size() - around) | std::views::reverse) {
            const auto kids = f.Refs.Children(at);
            switch (KindOf(f, at)) {
                case Kind::With:
                    if (auto found = Among(f, kids.subspan(1), name)) return *found;
                    break;
                case Kind::LetRec: {
                    const auto local = std::ranges::find(kids, Kind::Definition, [&](RefId r) { return KindOf(f, r); });
                    // Only the recursive bodies see the local definitions.
                    if (child != kids.front())
                        if (auto found = Among(f, {local, kids.end()}, name)) return *found;
                    for (const RefId r : std::span(kids.begin(), local))
                        if (KindOf(f, r) == Kind::RecDef && Value(f, r).Payload == name) return Place{&f, f.Refs.Children(r).front()};
                    break;
                }
                case Kind::Clause:
                case Kind::Rule:
                case Kind::Lambda:
                    if (child == kids.back() && std::ranges::any_of(kids.first(kids.size() - 1), [&](RefId r) { return Binds(f, r, name); }))
                        return std::unexpected(Parameter);
                    break;
                case Kind::Iterate:
                    if (child == kids.back() && Value(f, at).Payload == name) return std::unexpected("this is an iteration index");
                    break;
                case Kind::Environment:
                case Kind::Program:
                    Searched.clear();
                    if (auto found = InStatements(f, kids, name)) return *found;
                    break;
                default: break;
            }
            child = at;
        }
        return &f == Typed ? Lookup(Around, name, true) : std::unexpected(Nothing);
    }

    // Look the name up in the environment that an expression stands for.
    Found Member(Place of, StrId name) {
        if (--Steps < 0) return std::unexpected("this is defined by itself");
        switch (KindOf(*of.File, of.Ref)) {
            case Kind::Library:
            case Kind::Component: return InTarget(of, name);
            case Kind::Environment: return Lookup(of, name);
            case Kind::With: return Member(of.Child(0), name);
            case Kind::ModifLocalDef:
                if (auto found = Among(*of.File, of.File->Refs.Children(of.Ref).subspan(1), name)) return *found;
                return Member(of.Child(0), name);
            case Kind::Ident:
            case Kind::Access:
            case Kind::Apply: {
                const auto body = Definition(of);
                if (!body) return body.error() == Parameter ? std::unexpected(Evaluated) : body;
                // Only a function with all its arguments gives its body.
                const auto path = body->File->Refs.PathTo(body->Ref);
                const size_t params = body->File->Refs.Children(path[path.size() - 2]).size() - 1;
                const size_t args = KindOf(*of.File, of.Ref) == Kind::Apply ? of.File->Refs.Children(of.Ref).size() - 1 : 0;
                if (params == args) return Member(*body, name);
                break;
            }
            default: break;
        }
        return std::unexpected(Evaluated);
    }

    // Add the head of each definition among the statements, then those of the files that the statements import.
    void Heads(const ParsedFile &f, std::span<const RefId> statements, Names &out) {
        for (const RefId r : statements) {
            const Node &v = Value(f, r);
            if (KindOf(f, r) != Kind::Definition || (v.Aux != 0 && (v.Aux & Double) == 0)) continue;
            const RefId value = f.Refs.Children(f.Refs.Children(r).front()).back();
            if (Own && (KindOf(f, value) == Kind::Library || KindOf(f, value) == Kind::Component)) continue;
            const uint32_t begin = f.Refs.Refs[r].SpanBegin, body = f.Refs.Refs[value].OuterBegin;
            const std::string_view head = std::string_view(f.Text).substr(begin, body - begin);
            out.try_emplace(std::string(S.Terms.Str(v.Payload)), head.substr(0, head.find_last_not_of(" \t\r\n", head.rfind('=') - 1) + 1));
        }
        if (Own) return;
        for (const RefId r : statements | std::views::reverse)
            if (KindOf(f, r) == Kind::Import)
                if (const auto target = Target(f, r)) HeadsIn(*target, out);
    }
    void HeadsIn(const std::string &path, Names &out) {
        const ParsedFile &f = S.TermsOf(path);
        if (f.Refs.Refs.empty() || std::ranges::contains(Searched, &f)) return;
        Searched.push_back(&f);
        Heads(f, f.Refs.Children(f.Refs.Root()), out);
    }
    // Add a name that is written without parameters: the payload of an expression.
    void Plain(const ParsedFile &f, RefId r, Names &out) const {
        const std::string_view name = S.Terms.Lexeme(f.Refs.Refs[r].ValueId);
        out.try_emplace(std::string(name), name);
    }
    void Bound(const ParsedFile &f, RefId pattern, Names &out) const {
        if (KindOf(f, pattern) == Kind::Ident) Plain(f, pattern, out);
        for (const RefId r : f.Refs.Children(pattern)) Bound(f, r, out);
    }

    // Add every name that Lookup finds from around this expression.
    void InScope(Place from, Names &out) {
        const ParsedFile &f = *from.File;
        const auto path = f.Refs.PathTo(from.Ref);
        RefId child = from.Ref;
        for (const RefId at : std::span(path).first(path.size() - 1) | std::views::reverse) {
            const auto kids = f.Refs.Children(at);
            switch (KindOf(f, at)) {
                case Kind::LetRec:
                    for (const RefId r : kids)
                        if (KindOf(f, r) == Kind::RecDef) Plain(f, r, out);
                    if (child == kids.front()) break;
                    [[fallthrough]];
                case Kind::With: Heads(f, kids.subspan(1), out); break;
                case Kind::Clause:
                case Kind::Rule:
                case Kind::Lambda:
                    if (child == kids.back())
                        for (const RefId r : kids.first(kids.size() - 1)) Bound(f, r, out);
                    break;
                case Kind::Iterate:
                    if (child == kids.back()) Plain(f, at, out);
                    break;
                case Kind::Environment:
                case Kind::Program:
                    Searched.clear();
                    Heads(f, kids, out);
                    break;
                default: break;
            }
            child = at;
        }
    }

    // Add every name that Member finds in the environment that an expression stands for.
    void Members(Place of, Names &out) {
        if (--Steps < 0) return;
        const ParsedFile &f = *of.File;
        const auto kids = f.Refs.Children(of.Ref);
        switch (KindOf(f, of.Ref)) {
            case Kind::Library:
            case Kind::Component:
                Searched.clear();
                if (const auto path = Target(f, of.Ref)) HeadsIn(*path, out);
                break;
            case Kind::Environment: Heads(f, kids, out); break;
            case Kind::ModifLocalDef: Heads(f, kids.subspan(1), out); [[fallthrough]];
            case Kind::With: Members(of.Child(0), out); break;
            case Kind::Ident:
            case Kind::Access:
            case Kind::Apply:
                if (const auto body = Definition(of)) Members(*body, out);
                break;
            default: break;
        }
    }

    Found Definition(Place at) {
        const ParsedFile &f = *at.File;
        switch (KindOf(f, at.Ref)) {
            case Kind::Ident:
            case Kind::NegIdent: return Lookup(at, Value(f, at.Ref).Payload);
            case Kind::Access: return Member(at.Child(0), Value(f, at.Ref).Payload);
            case Kind::Component: return InTarget(at, S.Terms.InternStr("process"));
            case Kind::Apply:
            case Kind::ModifLocalDef: return Definition(at.Child(0));
            case Kind::Lambda: return Place{&f, f.Refs.Children(at.Ref).back()};
            default: return std::unexpected("this names no definition");
        }
    }
};

auto BodyIn(const Terms &terms) {
    return [&terms](Place at) {
        while (terms.KindOf(at.Term()) == Kind::Lambda) at = {at.File, at.File->Refs.Children(at.Ref).back()};
        return at;
    };
}

constexpr uint64_t Named = KindMask({Kind::Ident, Kind::NegIdent, Kind::Access, Kind::Component, Kind::Apply, Kind::ModifLocalDef, Kind::Lambda});

// The keywords that are written as calls, as NamesAt lists them.
constexpr std::string_view Calls[] = {
    "button(\"label\")",
    "checkbox(\"label\")",
    "component(\"file\")",
    "hbargraph(\"label\", min, max)",
    "hgroup(\"label\", x)",
    "hslider(\"label\", init, min, max, step)",
    "inputs(x)",
    "library(\"file\")",
    "nentry(\"label\", init, min, max, step)",
    "outputs(x)",
    "par(i, n, x)",
    "prod(i, n, x)",
    "route(ins, outs, pairs)",
    "seq(i, n, x)",
    "soundfile(\"label\", outputs)",
    "sum(i, n, x)",
    "tgroup(\"label\", x)",
    "vbargraph(\"label\", min, max)",
    "vgroup(\"label\", x)",
    "vslider(\"label\", init, min, max, step)",
};

} // namespace

std::expected<Place, const char *> DefinitionOf(Session &session, const std::string &path, std::string_view name) {
    return Resolver{session}.InFile(path, session.Terms.InternStr(name)).value_or(std::unexpected(Nothing)).transform(BodyIn(session.Terms));
}

std::expected<Place, const char *> DefinitionOf(Session &session, Place at) { return Resolver{session}.Definition(at).transform(BodyIn(session.Terms)); }

std::expected<std::vector<Place>, const char *> Inside(Session &session, Place at) {
    const Kind kind = session.Terms.KindOf(at.Term());
    const auto kids = at.File->Refs.Children(at.Ref);
    const bool applies = kind == Kind::Apply;
    const Kind head = applies ? session.Terms.KindOf(at.Child(0).Term()) : kind;
    if ((Named >> int(head)) & 1) return DefinitionOf(session, at).transform([](Place body) { return std::vector{body}; });
    if (kind == Kind::Case) return std::unexpected(Patterns);
    if (kind == Kind::Library || kind == Kind::Environment) return std::unexpected("an environment has no diagram of its own");

    std::vector<Place> operands;
    if (kind != Kind::Waveform)
        for (const RefId r : kids.subspan(applies))
            if (IsExpression(session.Terms.KindOf(at.File->Refs.Refs[r].ValueId))) operands.push_back({at.File, r});
    if (operands.empty()) return std::unexpected("there is nothing inside this stage");
    return operands;
}

std::vector<std::string> NamesAt(Session &session, Place at, std::string_view qualifier) {
    Resolver r{session};
    Names found;
    if (qualifier.empty()) {
        r.InScope(at, found);
        for (const std::string_view head : Calls) found.try_emplace(std::string(head.substr(0, head.find('('))), head);
        for (const Spelling &word : Keywords()) found.try_emplace(std::string(word.Text), word.Text);
    } else {
        // Follow `a.b` one member at a time, from the scope of the place.
        Found of = std::unexpected(Nothing);
        for (const auto part : std::views::split(qualifier, '.')) {
            const StrId name = session.Terms.InternStr(std::string_view(part));
            of = part.begin() == qualifier.begin() ? r.Lookup(at, name, true) : of.and_then([&](Place in) { return r.Member(in, name); });
        }
        if (of) r.Members(*of, found);
    }
    return found | std::views::values | std::ranges::to<std::vector>();
}

std::vector<std::string> MembersAt(Session &session, Place at) {
    Resolver r{session};
    Names scope;
    r.InScope(at, scope);
    r.Own = true;
    std::vector<std::pair<std::string, std::string>> found; // the name of each member, and how it is written from the place
    for (const auto &[name, head] : scope) {
        Names members;
        r.Steps = 64;
        if (const Found of = r.Lookup(at, session.Terms.InternStr(name), true)) r.Members(*of, members);
        for (const auto &[member, written] : members) found.emplace_back(member, std::format("{}.{}", name, written));
    }
    std::ranges::sort(found);
    return found | std::views::values | std::ranges::to<std::vector>();
}

std::vector<Span> UndefinedIn(Session &session, Place at, std::string_view text) {
    const ParsedFile typed{{ParseExpression(session.Terms, text)}, at.File->Path, std::string(text)};
    std::vector<Span> out;
    if (typed.Root == NoTerm) return out;
    Resolver r{session};
    r.Typed = &typed, r.Around = at;
    // Return whether a name under the expression is undefined. What a pattern binds is no use of a name.
    const auto visit = [&](RefId ref, const auto &self) -> bool {
        const Kind kind = r.KindOf(typed, ref);
        const auto parts = typed.Refs.Children(ref);
        bool found = false;
        for (const RefId part : kind == Kind::Clause || kind == Kind::Rule || kind == Kind::Lambda ? parts.last(1) : parts) found |= self(part, self);
        if (found || (kind != Kind::Ident && kind != Kind::NegIdent && kind != Kind::Access)) return found;
        r.Steps = 64;
        const Found definition = r.Definition({&typed, ref});
        if (definition || definition.error() != Nothing) return false;
        out.push_back({typed.Refs.Refs[ref].SpanBegin, typed.Refs.Refs[ref].SpanEnd});
        return true;
    };
    visit(typed.Refs.Root(), visit);
    return out;
}

} // namespace faustlens
