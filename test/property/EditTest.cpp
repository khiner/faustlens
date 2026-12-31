// Check bounded splices and source retention across generated corpus edits.
#include "syntax/Edit.h"
#include "conformance/CircuitCompare.h"
#include "eval/Evaluation.h"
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

namespace {

// Return text without its blanks, which a moved line can have more or fewer of.
std::string Dense(std::string_view text) {
    return text | std::views::filter([](char c) { return c != ' ' && c != '\t'; }) | std::ranges::to<std::string>();
}

// Return the program that an extraction makes: the call in place of the stage, and the definition where the edit puts it.
ValueId Extracted(Loaded &l, const Edit &e, StrId name) {
    auto clause = l.Terms.Children(e.Value) | std::views::drop(1) | std::ranges::to<std::vector>();
    clause.push_back(l.Ed->ValueOf(e.Target));
    const ValueId definition = l.Terms.Make(Kind::Definition, 0, name, 0, {l.Terms.Make(Kind::Clause, clause)});
    ValueId out = e.Value;
    for (RefId child = e.Target, parent = l.Ed->Parent(child); parent != NoRef; child = parent, parent = l.Ed->Parent(child)) {
        const auto refs = l.R.Refs.Children(parent);
        auto kids = l.Terms.Children(l.Ed->ValueOf(parent)) | std::ranges::to<std::vector>();
        kids[size_t(std::ranges::find(refs, child) - refs.begin())] = out;
        if (parent != e.Into) out = l.Terms.Rebuild(l.Ed->ValueOf(parent), kids);
        else if (l.Ed->KindAt(parent) == Kind::With) kids.push_back(definition), out = l.Terms.Make(Kind::With, kids);
        else kids.back() = l.Terms.Make(Kind::With, {kids.back(), definition}), out = l.Terms.Rebuild(l.Ed->ValueOf(parent), kids);
    }
    return out;
}

} // namespace

TEST_CASE("extract: a stage moves into a definition with its comments, the other bytes stay, and the text parses to the program with that definition") {
    const Sweep m = SweepFiles([](const CorpusFile &f, Loaded &l, Sweep &sw) {
        const StrId name = l.Terms.InternStr("fl_probe");
        // The checks read all the text of a stage, which is long in a definition of very many expressions: there only some are extracted.
        const auto statements = l.R.Refs.Children(l.R.Refs.Root());
        RefId largest = 0, end = RefId(l.R.Refs.Refs.size());
        for (const RefId begin : statements | std::views::reverse) largest = std::max(largest, end - begin), end = begin;
        const RefId step = std::max<RefId>(1, largest / 2048);
        // The edited text is parsed at about 96 of the refs that are tried.
        const size_t every = step * std::max<size_t>(1, l.R.Refs.Refs.size() / step / 96);
        for (RefId i = 0; i < l.R.Refs.Refs.size(); i += step) {
            const Edit e = l.Ed->Extract(i, "fl_probe");
            if (!e) continue;
            ++sw.A;
            const auto fail = [&](const char *why) { sw.Failures.push_back(std::format("{} extract at ref {}: {}", f.Relative, i, why)); };
            const TermRef &stage = l.R.Refs.Refs[i];
            const EditScript script = l.Ctx->Splice(e);
            // One replacement writes the call over the stage, and the other only adds the definition, after the stage and inside what holds it.
            const TermRef &into = l.R.Refs.Refs[e.Into];
            if (script.size() != 2 || script[0].Begin != stage.OuterBegin || script[0].End != stage.OuterEnd || Trim(script[0].Text) != e.Spelling)
                return fail("the stage is not replaced by the call");
            if (script[1].Begin != script[1].End || script[1].Begin < stage.OuterEnd || script[1].Begin > into.OuterEnd)
                return fail("the definition is not added after the stage");
            if (!Dense(script[1].Text).contains(Dense(std::string_view(f.Text).substr(stage.SpanBegin, stage.SpanEnd - stage.SpanBegin))))
                return fail("the definition does not have the text of the stage");
            if (!CommentsSalvaged(l, f, {{stage.OuterBegin, stage.OuterEnd, script[1].Text}}, sw.B)) return fail("comment lost");
            if (i % every != 0) continue;
            const ParseResult r = Parse(l.Terms, ApplyScript(f.Text, script));
            if (!r.Diags.empty()) return fail("the text does not parse");
            if (r.Root != Extracted(l, e, name)) return fail("the text parses to a different program");
        }
    });
    Report(m, std::format("extractions at {} refs, moving {} comments", m.A, m.B));
    CHECK(m.A == 226027);
}

TEST_CASE("extract: a program evaluates to the same circuit after a stage that it reaches is extracted, also as a word of the program that is not refused") {
    struct Tally {
        size_t Programs = 0, Stages = 0, Called = 0;
        std::string Failure;
    };
    Tally all;
    for (const Tally &t : MapEach<Tally>(WholeCorpus(), [](const CorpusFile &file) {
             Tally out;
             Session s;
             s.AddSearchPath(file.Path.parent_path());
             const std::string path = file.Path.string();
             s.SetBuffer(path, file.Text);
             const ParsedFile original = s.TermsOf(path); // a copy, because the session parses the file again in place
             const Evaluation before = Evaluate(s, path);
             if (!original.Ok() || before.Process == NoCircuit) return out;
             ++out.Programs;
             std::vector<bool> evaluated(s.Terms.Size());
             for (const auto &[key, circuit] : before.Results) evaluated[key >> 32] = true;
             std::vector<RefId> reached;
             for (RefId r = 0; r < original.Refs.Refs.size(); ++r)
                 if (evaluated[original.Refs.Refs[r].ValueId]) reached.push_back(r);
             EditContext ed(s.Terms, original.Refs);
             const SpliceContext sc(s.Terms, original.Text, original.Refs, original.Tokens);
             // A stage is also extracted as a word that the program has, which is refused where the definition would change what the word means.
             std::vector<StrId> words;
             for (const TermRef &ref : original.Refs.Refs)
                 if (const Kind kind = s.Terms.KindOf(ref.ValueId);
                     kind == Kind::Ident || kind == Kind::Definition || kind == Kind::Iterate || kind == Kind::Str)
                     words.push_back(s.Terms.Get(ref.ValueId).Payload);
             size_t turn = 0;
             for (size_t at = 0; at < reached.size() && out.Failure.empty(); at += std::max<size_t>(1, reached.size() / 12))
                 for (const std::string &word : {std::string("fl_probe"), std::string(s.Terms.Str(words[turn++ * 7919 % words.size()]))}) {
                     const Edit e = ed.Extract(reached[at], word);
                     if (!e) continue;
                     ++out.Stages;
                     out.Called += s.Terms.KindOf(e.Value) == Kind::Apply;
                     s.SetBuffer(path, ApplyScript(original.Text, sc.Splice(e)));
                     const Evaluation after = Evaluate(s, path);
                     if (const auto same = Isomorphic(before.Circuits, before.Process, after.Circuits, after.Process); !same)
                         out.Failure = std::format("{} extract at ref {} as {}: {}", file.Relative, reached[at], word, same.error().substr(0, 300));
                 }
             return out;
         })) {
        if (!t.Failure.empty()) FAIL_CHECK(t.Failure);
        all.Programs += t.Programs, all.Stages += t.Stages, all.Called += t.Called;
    }
    MESSAGE(all.Stages, " stages of ", all.Programs, " programs, ", all.Called, " with parameters");
    CHECK(all.Stages == 10617);
    CHECK(all.Called == 154);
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
