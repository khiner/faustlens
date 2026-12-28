// Check bounded splices and source retention across generated corpus edits.
#include "syntax/Edit.h"
#include "property/Corpus.h"
#include "property/Retentive.h"
#include "syntax/Parser.h"
#include "syntax/Splice.h"

#include "doctest.h"

#include <algorithm>
#include <charconv>
#include <format>
#include <ranges>
#include <span>
#include <string>
#include <vector>

using namespace faustlens;
using namespace faustlens::test;

namespace {

struct Check {
    const CorpusFile &F;
    Loaded &L;
    Sweep &Sw;
    size_t Budget = 96;

    // Return the first source ref whose required bytes were removed.
    template<class Retain> bool Run(const char *what, RefId at, const Edit &e, Retain retain, ValueId added_value = NoTerm) {
        const TermRef &t = L.R.Refs.Refs[e.Target];
        const EditScript script = L.Ctx->Splice(e);
        ++Sw.A;
        if (const char *why = BadScript(script, t)) return Fail(what, at, why);
        if (const RefId lost = retain(script); lost != NoRef)
            return Fail(what, at, std::format("ref {} ({}) lost its bytes", lost, KindName(L.Terms.KindOf(L.R.Refs.Refs[lost].ValueId))));
        // Typed text takes the place of the comments in what it replaces.
        if (e.Spelling.empty() && !CommentsSalvaged(L, F, script, Sw.B)) return Fail(what, at, "comment lost");
        if (Budget == 0 || at % std::max<size_t>(1, L.R.Refs.Refs.size() / 96) != 0) return true;
        --Budget;
        ValueId expected = e.Value;
        std::vector<uint32_t> target_path;
        for (RefId child = e.Target, parent = L.Ed->Parent(child); parent != NoRef; child = parent, parent = L.Ed->Parent(child)) {
            const auto refs = L.R.Refs.Children(parent);
            target_path.push_back(uint32_t(std::ranges::find(refs, child) - refs.begin()));
            auto kids = L.Terms.Children(L.Ed->ValueOf(parent)) | std::ranges::to<std::vector>();
            kids[target_path.back()] = expected;
            expected = L.Terms.Rebuild(L.Ed->ValueOf(parent), kids);
        }
        const std::string text = ApplyScript(F.Text, script);
        const ParseResult r = Parse(L.Terms, text);
        if (!r.Diags.empty()) return Fail(what, at, std::format("spliced text does not parse ({})", CodeName(r.Diags[0].Code)));
        if (r.Root != expected) return Fail(what, at, "spliced text parses to a different program");
        RefId target = r.Refs.Root();
        for (auto it = target_path.rbegin(); it != target_path.rend(); ++it) target = r.Refs.Children(target)[*it];
        for (const SourceLink &link : e.Links) {
            RefId dest = target;
            for (const uint32_t index : link.Path) dest = r.Refs.Children(dest)[index];
            const TermRef &old = L.R.Refs.Refs[link.Source], &now = r.Refs.Refs[dest];
            const std::string_view bytes(F.Text.data() + old.OuterBegin, old.OuterEnd - old.OuterBegin);
            const std::string_view retained(text.data() + now.OuterBegin, now.OuterEnd - now.OuterBegin);
            if (retained.find(bytes) == std::string_view::npos) return Fail(what, at, "linked bytes missing at their destination occurrence");
        }
        // The part that no source gives is at its path.
        if (added_value != NoTerm) {
            RefId dest = r.Refs.Root();
            for (const uint32_t index : L.Ed->Added(e)) {
                if (index >= r.Refs.Children(dest).size()) return Fail(what, at, "the path of the added part leads nowhere");
                dest = r.Refs.Children(dest)[index];
            }
            if (r.Refs.Refs[dest].ValueId != added_value) return Fail(what, at, "the added part is not at its path");
        }
        return true;
    }

    bool Run(const char *what, RefId at, const Edit &e, const std::vector<uint32_t> &path = {}, RefId dropped = NoRef, ValueId added_value = NoTerm) {
        return Run(what, at, e, [&](const EditScript &script) { return LostBytes(L, F.Text, e.Target, path, dropped, script); }, added_value);
    }

    bool Fail(const char *what, RefId at, const std::string &why) {
        Sw.Failures.push_back(std::format("{} {} at ref {}: {}", F.Relative, what, at, why));
        return false;
    }
};

bool Decimal(const Loaded &l, RefId r, uint32_t *out) {
    const ValueId v = l.R.Refs.Refs[r].ValueId;
    if (l.Terms.KindOf(v) != Kind::Int) return false;
    const std::string_view s = l.Terms.Lexeme(v);
    return std::from_chars(s.data(), s.data() + s.size(), *out).ec == std::errc();
}

// Check retained route counts and entries after rebuilding comma nodes.
RefId LostEntry(const Loaded &l, std::string_view src, RefId route, std::span<const RefId> gone, const EditScript &script) {
    const TermRef &t0 = l.R.Refs.Refs[route];
    std::vector<RefId> stack{route};
    while (!stack.empty()) {
        const RefId r = stack.back();
        stack.pop_back();
        if (std::ranges::contains(gone, r)) continue;
        if (r != route && l.Terms.KindOf(l.R.Refs.Refs[r].ValueId) != Kind::Par && !Survives(l, src, l.R.Refs.Refs[r], t0, script)) return r;
        for (const RefId c : l.R.Refs.Children(r)) stack.push_back(c);
    }
    return NoRef;
}

struct Connective {
    Kind Kind;
    uint8_t Form;
};
constexpr Connective Connectives[] = {
    {Kind::Seq, 0},     {Kind::Par, 0}, {Kind::Split, 0}, {Kind::Merge, uint8_t(MergeSpelling::Colon)}, {Kind::Merge, uint8_t(MergeSpelling::Plus)},
    {Kind::RecComp, 0},
};

// Report at most one failure per file.
template<class AtRef> Sweep SweepRefs(AtRef at) {
    return SweepFiles([&at](const CorpusFile &f, Loaded &l, Sweep &sw) {
        Check ck{f, l, sw};
        for (RefId i = 0; i < l.R.Refs.Refs.size(); ++i)
            if (!at(ck, *l.Ed, i)) break;
    });
}

std::string Counts(const Sweep &m, const char *what) { return std::format("{} at {} refs, salvaging {} comments", what, m.A, m.B); }

} // namespace

TEST_CASE("wrap and insert: a new stage leaves every other node's bytes alone") {
    const Sweep m = SweepRefs([](Check &ck, EditContext &ed, RefId i) {
        const ValueId probe = ck.L.Terms.MakeLeaf(Kind::Ident, ck.L.Terms.InternStr("fl_probe"));
        // Cycle connective and side choices across refs.
        const Connective &c = Connectives[i % std::size(Connectives)];
        const Side side = (i / std::size(Connectives)) % 2 ? Side::Before : Side::After;
        const Edit e = ed.Compose(i, c.Kind, c.Form, side, probe);
        return !e || ck.Run("compose", i, e, {}, NoRef, probe);
    });
    Report(m, Counts(m, "compositions"));
    CHECK(m.A == 426061);
}

TEST_CASE("delete: removing a stage leaves the other one's bytes alone") {
    const Sweep m = SweepRefs([](Check &ck, EditContext &ed, RefId i) {
        const Edit e = ed.Delete(i);
        // Exclude the deleted stage from retention requirements.
        return !e || ck.Run("delete", i, e, {}, i);
    });
    Report(m, Counts(m, "deletions"));
    CHECK(m.A == 240422);
}

TEST_CASE("retext: typed text only changes the bytes of its stage, and parses to the expression it spells in every place") {
    constexpr const char *Typed[] = {"fl_probe", "fl_a : fl_b", "fl_a, fl_b", "*(fl_a)", "fl_f(1, 2) /* note */ ~ fl_g", "-fl_a", "fl_a with { fl_a = 1; }",
                                     "987654"};
    const Sweep m = SweepRefs([&](Check &ck, EditContext &ed, RefId i) {
        const Edit e = ed.Retext(i, Typed[i % std::size(Typed)]);
        return !e || ck.Run("retext", i, e, [](const EditScript &) { return NoRef; }, e.Value);
    });
    Report(m, std::format("retexts at {} refs", m.A));
    CHECK(m.A == 430017);
}

TEST_CASE("rewire: a route's other entries keep their bytes") {
    const Sweep m = SweepRefs([](Check &ck, EditContext &ed, RefId i) {
        const Loaded &l = ck.L;
        if (l.Terms.KindOf(l.R.Refs.Refs[i].ValueId) != Kind::Route) return true;
        const std::vector<RefId> entries = ed.EntryRefs(i);
        const Edit add = ed.Connect(i, 1, 1);
        if (add && !ck.Run("connect", i, add, [&](const EditScript &s) { return LostEntry(l, ck.F.Text, i, {}, s); })) return false;
        uint32_t in = 0, out = 0;
        if (entries.size() < 2 || !Decimal(l, entries[0], &in) || !Decimal(l, entries[1], &out)) return true;
        const Edit drop = ed.Disconnect(i, in, out);
        const std::vector<RefId> gone{entries[0], entries[1]};
        return !drop || ck.Run("disconnect", i, drop, [&](const EditScript &s) { return LostEntry(l, ck.F.Text, i, gone, s); });
    });
    Report(m, std::format("rewires at {} routes", m.A));
    CHECK(m.A == 55);
}

TEST_CASE("Hippocraticness: an identity edit from the catalogue is byte-identical") {
    const Sweep m = SweepFiles([](const CorpusFile &f, Loaded &l, Sweep &sw) {
        EditContext &ed = *l.Ed;
        for (RefId i = 0; i < l.R.Refs.Refs.size(); ++i) {
            const ValueId v = l.R.Refs.Refs[i].ValueId;
            const TermRef &t = l.R.Refs.Refs[i];
            const Edit e = ed.Retext(i, std::string_view(f.Text).substr(t.SpanBegin, t.SpanEnd - t.SpanBegin));
            if (!e) continue;
            ++sw.A;
            if (e.Value != v) {
                sw.Failures.push_back(std::format("{} ref {}: retext to its own text built a different value", f.Relative, i));
                break;
            }
            if (!l.Ctx->Splice(e).empty()) {
                sw.Failures.push_back(std::format("{} ref {}: retext to its own text changed bytes", f.Relative, i));
                break;
            }
        }
        for (RefId i = 0; i < l.R.Refs.Refs.size(); ++i) {
            if (l.Terms.KindOf(l.R.Refs.Refs[i].ValueId) != Kind::Route) continue;
            const std::vector<RefId> entries = ed.EntryRefs(i);
            uint32_t in = 0, out = 0;
            if (entries.size() < 2 || !Decimal(l, entries[0], &in) || !Decimal(l, entries[1], &out)) continue;
            const Edit e = ed.Connect(i, in, out);
            if (!e) continue;
            ++sw.B;
            if (!l.Ctx->Splice(e).empty()) {
                sw.Failures.push_back(std::format("{} ref {}: connecting a wired pair changed bytes", f.Relative, i));
                break;
            }
        }
    });
    Report(m, std::format("identity retexts at {} refs, identity connects at {} routes", m.A, m.B));
    CHECK(m.A == 457716);
    CHECK(m.B == 22);
}
