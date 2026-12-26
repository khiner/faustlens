// Compare compiles in an edited session with compiles in a fresh one, including failures.
#include "property/Corpus.h"
#include "query/Source.h"
#include "signal/Graph.h"
#include "signal/Ui.h"

#include "doctest.h"

#include <cstdint>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <string>
#include <vector>

using namespace faustlens;
using namespace faustlens::test;

namespace {

namespace fs = std::filesystem;

void Flatten(const UiNode &n, const std::string &prefix, std::string &out) {
    const std::string here = std::format("{}/{}", prefix, n.Label);
    out +=
        n.IsGroup ? std::format("group {} {}\n", here, n.Orient) : std::format("widget {} {} {} {} {} {}\n", here, int(n.Kind), n.Init, n.Min, n.Max, n.Step);
    for (const auto &[key, values] : n.Meta)
        for (const auto &value : values) out += std::format("  {}: {}\n", key, value);
    for (const UiNode &c : n.Children) Flatten(c, here, out);
}

// Print everything a compile produces, one fact per line.
// Term ids depend on the session, so diagnostics are located in the text of each file the program reads.
std::string Describe(Session &s, const Graph &g) {
    std::string out = std::format("arity {} {}\n", g.Arity.Ins, g.Arity.Outs);
    if (g.Ok) {
        const auto plan = g.Lower();
        out += plan ? std::format("plan {:016x}\n", Hash(*plan)) : std::format("not lowered: {}\n", plan.error());
        Flatten(g.Ui(), "", out);
    }
    for (const auto &[key, value] : g.Evaluation.Metadata.Entries) out += std::format("declare {}: {}\n", key, value);
    for (const Diagnostic &d : g.Diagnostics(s)) {
        out += std::format("{} {} {}:", int(d.Severity), CodeName(d.Code), d.Payload);
        for (const auto &[path, _] : g.Evaluation.Inputs.Files) {
            if (d.Subject == NoValue && s.Terms.Str(d.File) != path) continue;
            for (const Span &at : d.Subject == NoValue ? std::vector{Span{d.Begin, d.End}} : Marks(s.TermsOf(path), d.Subject))
                out += std::format(" {}[{},{})", path, at.Begin, at.End);
        }
        out += '\n';
    }
    return out;
}

// Return the first line of a that b does not have in the same place, with b's line.
std::string FirstDifference(const std::string &a, const std::string &b) {
    std::vector<std::string_view> theirs;
    ForEachLine(b, [&](std::string_view line) { return theirs.push_back(line), true; });
    std::string out;
    size_t at = 0;
    ForEachLine(a, [&](std::string_view line) {
        const std::string_view other = at < theirs.size() ? theirs[at] : std::string_view();
        ++at;
        if (line == other) return true;
        out = std::format("edited `{}`, fresh `{}`", line, other);
        return false;
    });
    return out;
}

struct Rng {
    uint64_t S;
    uint32_t Next() {
        S ^= S << 13;
        S ^= S >> 7;
        S ^= S << 17;
        return uint32_t(S >> 32);
    }
    size_t Below(size_t n) { return n == 0 ? 0 : Next() % n; }
};

// Generate both valid and invalid edits.
std::string Edit(const std::string &text, Rng &r, std::string &what) {
    std::string out = text;
    // npos + 1 is the start of the text.
    const auto line = [&] { return out.rfind('\n', r.Below(out.size())) + 1; };
    switch (r.Below(6)) {
        case 0: {
            what = "insert a comment";
            out.insert(line(), "// an edit\n");
            return out;
        }
        case 1: {
            what = "insert a blank line";
            out.insert(line(), "\n");
            return out;
        }
        case 2: {
            what = "append an unused definition";
            out += "\nunused_by_the_property = 1;\n";
            return out;
        }
        case 3: {
            what = "perturb a digit";
            std::vector<size_t> digits;
            for (size_t i = 0; i < out.size(); ++i)
                if (out[i] >= '0' && out[i] <= '9') digits.push_back(i);
            if (digits.empty()) return out;
            const size_t at = digits[r.Below(digits.size())];
            out[at] = char('0' + (out[at] - '0' + 1 + r.Below(8)) % 10);
            return out;
        }
        case 4: {
            what = "delete a line";
            const size_t begin = line(), end = out.find('\n', begin);
            out.erase(begin, end == std::string::npos ? end : end + 1 - begin);
            return out;
        }
        default: {
            what = "insert a stray character";
            static constexpr char Stray[] = "(),:~<>!_*+/";
            const size_t at = r.Below(out.size() + 1);
            out.insert(at, 1, Stray[r.Below(sizeof Stray - 1)]);
            return out;
        }
    }
}

// How the root program reads the edited file.
struct Role {
    const char *Name, *Root; // a null root edits the program itself
};
constexpr Role Roles[] = {
    {"root", nullptr},
    {"imported", "import(\"{}\");\n"},
    {"library", "process = library(\"{}\").process;\n"},
    {"component", "process = component(\"{}\");\n"},
};

struct Case {
    fs::path Path;
    Role Role;
};

struct Verdict {
    std::string Name, Why;
    int Reused = 0;
};

constexpr int Edits = 6;

Verdict Sweep(const Case &c) {
    Verdict v{.Name = std::format("{} as {}", c.Path.stem().string(), c.Role.Name)};
    const fs::path edited = fs::weakly_canonical(c.Path);
    const std::string root = c.Role.Root ? (edited.parent_path() / "edited_session_root.dsp").string() : edited.string();
    std::string text = ReadText(c.Path);
    const auto load = [&](Session &s) {
        if (c.Role.Root) s.SetBuffer(root, std::vformat(c.Role.Root, std::make_format_args(static_cast<const std::string &>(edited.filename().string()))));
        s.SetBuffer(edited.string(), text);
    };

    Session session;
    load(session);
    auto program = std::make_unique<Graph>(session, root);
    if (!program->Ok) {
        v.Why = "the unedited program does not compile";
        return v;
    }

    // Seed from the name for reproducible failures.
    Rng rng{0x9E3779B97F4A7C15ull ^ std::hash<std::string>{}(v.Name)};
    for (int step = 0; step < Edits; ++step) {
        std::string what;
        text = Edit(text, rng, what);
        session.SetBuffer(edited.string(), text);
        // Reuse the program as an editor does when no input changed.
        const bool reused = session.Unchanged(program->Evaluation.Inputs);
        if (reused) ++v.Reused;
        else program = std::make_unique<Graph>(session, root);

        Session fresh;
        load(fresh);
        const Graph expected(fresh, root);
        const std::string ours = Describe(session, *program), theirs = Describe(fresh, expected);
        if (ours == theirs) continue;
        v.Why = std::format("step {} ({}{}): {}", step, what, reused ? ", reused" : "", FirstDifference(ours, theirs));
        return v;
    }
    return v;
}

} // namespace

TEST_CASE("an edited session compiles as a fresh one does, whichever file is edited") {
    const auto paths = DspPaths();
    REQUIRE(paths.size() == 101);
    std::vector<Case> cases;
    for (const Role &role : Roles)
        for (const auto &path : paths) cases.push_back({path, role});
    int reused = 0;
    for (const auto &result : MapEach<Verdict>(cases, Sweep)) {
        INFO(result.Name);
        CHECK_MESSAGE(result.Why.empty(), result.Why);
        reused += result.Reused;
    }
    // Comment and blank-line edits reuse the program.
    CHECK(reused > 0);
}
