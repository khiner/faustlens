#include "property/Corpus.h"
#include "property/Retentive.h"
#include "syntax/Edit.h"
#include "syntax/Parser.h"
#include "syntax/Printer.h"
#include "syntax/Splice.h"
#include "unit/Syntax.h"

#include "doctest.h"

#include <format>
#include <ranges>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

using namespace faustlens;
using namespace faustlens::test;

namespace {

ValueId ReplaceAt(Terms &t, ValueId root, std::span<const uint32_t> path, ValueId replacement) {
    if (path.empty()) return replacement;
    auto kids = t.Children(root) | std::ranges::to<std::vector>();
    kids[path[0]] = ReplaceAt(t, kids[path[0]], path.subspan(1), replacement);
    return t.Rebuild(root, kids);
}

// Write the path from a term down to a number under it, or return false when it has none.
bool LiteralPath(const Terms &t, ValueId v, std::vector<uint32_t> &path) {
    const auto has = [&](ValueId term) { return t.Has(term, Kind::Int) || t.Has(term, Kind::Real); };
    if (!has(v)) return false;
    while (t.KindOf(v) != Kind::Int && t.KindOf(v) != Kind::Real) {
        const auto kids = t.Children(v);
        path.push_back(uint32_t(std::ranges::find_if(kids, has) - kids.begin()));
        v = kids[path.back()];
    }
    return true;
}

} // namespace

TEST_CASE("the corpus is covered by tokens, parses and round-trips, but for the pinned rejections") {
    size_t files = 0, accepted = 0;
    for (const CorpusFile &f : WholeCorpus()) {
        INFO(f.Relative);
        ++files;
        CheckTiling(f.Text);
        if (IsPinnedRejection(f.Relative)) {
            CHECK_FALSE(Accepts(f.Text));
            continue;
        }
        ++accepted;
        CheckPutGet(f.Text);
    }
    CHECK(files == 689);
    CHECK(accepted == 665);
}

TEST_CASE("a term is under another as its ref is, and the kinds recorded for a term are those of its ref and of the refs under that") {
    size_t refs = 0;
    for (const CorpusFile &f : WholeCorpus()) {
        Terms t;
        const RefTree tree = Parse(t, f.Text).Refs;
        // Children come after their parent, so each ref is reached after the refs under it.
        std::vector<uint64_t> kinds(tree.Refs.size());
        for (RefId r = RefId(tree.Refs.size()); r-- > 0;) {
            const ValueId v = tree.Refs[r].ValueId;
            kinds[r] = KindMask({t.KindOf(v)});
            for (const RefId kid : tree.Children(r)) kinds[r] |= kinds[kid];
            const bool same = std::ranges::equal(tree.Children(r), t.Children(v), {}, [&](RefId kid) { return tree.Refs[kid].ValueId; });
            if (!same || kinds[r] != t.Kinds[v]) FAIL(f.Relative, " ref ", r);
        }
        refs += tree.Refs.size();
    }
    CHECK(refs > 3'000'000);
}

TEST_CASE("Hippocraticness: an identity edit at every ref is byte-identical") {
    size_t refs = 0;
    for (const CorpusFile &f : WholeCorpus()) {
        const Loaded l(f);
        if (!l.R.Diags.empty()) continue;
        for (RefId i = 0; i < l.R.Refs.Refs.size(); ++i) {
            ++refs;
            if (l.Ctx->Splice(i, l.Ed->ValueOf(i)).empty()) continue;
            FAIL_CHECK(f.Relative, " ref ", i, " (", KindName(l.Ed->KindAt(i)), ")");
            break;
        }
    }
    MESSAGE("identity edits at ", refs, " refs");
}

TEST_CASE("Retentiveness: a changed literal leaves every other node's bytes alone") {
    const Sweep m = SweepFiles([](const CorpusFile &f, Loaded &l, Sweep &sw) {
        const ValueId replacement = l.Terms.MakeLeaf(Kind::Int, l.Terms.InternStr("987654"));
        struct Rewrite {
            ValueId Value;
            std::vector<uint32_t> Path;
        };
        std::unordered_map<ValueId, Rewrite> rewrites;
        size_t budget = ReparseBudget;
        for (RefId i = 0; i < l.R.Refs.Refs.size(); ++i) {
            const TermRef &t = l.R.Refs.Refs[i];
            auto it = rewrites.find(t.ValueId);
            if (it == rewrites.end()) {
                Rewrite made{t.ValueId, {}};
                if (LiteralPath(l.Terms, t.ValueId, made.Path)) made.Value = ReplaceAt(l.Terms, t.ValueId, made.Path, replacement);
                it = rewrites.emplace(t.ValueId, std::move(made)).first;
            }
            const Rewrite &rw = it->second;
            if (rw.Value == t.ValueId) continue;
            const EditScript script = l.Ctx->Splice(i, rw.Value);
            ++sw.A;
            if (const char *why = BadScript(script, t)) {
                sw.Failures.push_back(std::format("{} ref {}: {}", f.Relative, i, why));
                break;
            }
            if (const RefId lost = LostBytes(l, f.Text, i, rw.Path, NoRef, script); lost != NoRef) {
                sw.Failures.push_back(
                    std::format("{} ref {}: ref {} ({}) lost its bytes", f.Relative, i, lost, KindName(l.Terms.KindOf(l.R.Refs.Refs[lost].ValueId)))
                );
                break;
            }
            if (budget == 0) continue;
            --budget;
            ++sw.B;
            Terms fresh;
            if (!Parse(fresh, ApplyScript(f.Text, script)).Diags.empty()) {
                sw.Failures.push_back(std::format("{} ref {}: spliced text does not parse", f.Relative, i));
                break;
            }
        }
    });
    Report(m, std::format("literal rewrites at {} refs, {} reparsed", m.A, m.B));
}

TEST_CASE("Retentiveness: an inserted stage keeps the comments under it") {
    const Sweep m = SweepFiles([](const CorpusFile &f, Loaded &l, Sweep &sw) {
        const ValueId probe = l.Terms.MakeLeaf(Kind::Ident, l.Terms.InternStr("fl_probe"));
        size_t budget = ReparseBudget;
        for (RefId i = 0; i < l.R.Refs.Refs.size(); ++i) {
            const TermRef &t = l.R.Refs.Refs[i];
            if (!l.AcceptsExpression(i)) continue;
            ValueId rewritten;
            if (l.Terms.KindOf(t.ValueId) == Kind::Seq) {
                const ValueId inner = l.Terms.Make(Kind::Seq, {probe, l.Terms.Child(t.ValueId, 1)});
                rewritten = l.Terms.Make(Kind::Seq, {l.Terms.Child(t.ValueId, 0), inner});
            } else {
                rewritten = l.Terms.Make(Kind::Seq, {t.ValueId, probe});
            }
            const EditScript script = l.Ctx->Splice(i, rewritten);
            ++sw.A;
            if (const char *why = BadScript(script, t)) {
                sw.Failures.push_back(std::format("{} ref {}: {}", f.Relative, i, why));
                break;
            }
            if (!CommentsSalvaged(l, f, script, sw.B)) {
                sw.Failures.push_back(std::format("{} ref {}: comment lost", f.Relative, i));
                break;
            }
            if (budget == 0) continue;
            --budget;
            Terms fresh;
            if (!Parse(fresh, ApplyScript(f.Text, script)).Diags.empty()) {
                sw.Failures.push_back(std::format("{} ref {}: spliced text does not parse", f.Relative, i));
                break;
            }
        }
    });
    Report(m, std::format("stage insertions at {} refs, salvaging {} comments", m.A, m.B));
}

TEST_CASE("Retentiveness: rewriting to a value from outside the target stays inside it") {
    const Sweep m = SweepFiles([](const CorpusFile &f, Loaded &l, Sweep &sw) {
        if (l.R.Refs.Refs.size() < 4) return;
        // Choose text outside all edit targets from the first statement.
        const auto top = l.R.Refs.Children(0);
        if (top.empty()) return;
        const uint32_t boundary = l.R.Refs.Refs[top.front()].OuterEnd;
        ValueId outside = NoTerm;
        for (RefId j = 1; j < l.R.Refs.Refs.size(); ++j) {
            const TermRef &o = l.R.Refs.Refs[j];
            if (o.OuterBegin >= boundary) break;
            if (o.OuterEnd <= boundary && IsExpression(l.Terms.KindOf(o.ValueId))) outside = o.ValueId;
        }
        if (outside == NoTerm) return;
        for (RefId i = 0; i < l.R.Refs.Refs.size(); ++i) {
            const TermRef &t = l.R.Refs.Refs[i];
            if (t.OuterBegin < boundary || !l.AcceptsExpression(i)) continue;
            if (const char *why = BadScript(l.Ctx->Splice(i, outside), t)) {
                sw.Failures.push_back(std::format("{} ref {}: {}", f.Relative, i, why));
                break;
            }
            ++sw.A;
        }
    });
    Report(m, std::format("out-of-target rewrites at {} refs", m.A));
    CHECK(m.A > 1000);
}

TEST_CASE("identity splices after a structural edit") {
    size_t files = 0;
    for (const CorpusFile &f : WholeCorpus()) {
        Loaded l(f);
        if (!l.R.Diags.empty()) continue;
        const ValueId replacement = l.Terms.MakeLeaf(Kind::Int, l.Terms.InternStr("987654"));

        std::string once;
        for (RefId i = 0; i < l.R.Refs.Refs.size() && once.empty(); ++i) {
            std::vector<uint32_t> path;
            if (!LiteralPath(l.Terms, l.R.Refs.Refs[i].ValueId, path)) continue;
            const ValueId rewritten = ReplaceAt(l.Terms, l.R.Refs.Refs[i].ValueId, path, replacement);
            if (rewritten == l.R.Refs.Refs[i].ValueId) continue;
            const EditScript script = l.Ctx->Splice(i, rewritten);
            if (!script.empty()) once = ApplyScript(f.Text, script);
        }
        if (once.empty()) continue;
        ++files;

        Terms t2;
        const ParseResult r2 = Parse(t2, once);
        if (!r2.Diags.empty()) {
            FAIL_CHECK(f.Relative, ": spliced text does not parse");
            continue;
        }
        const SpliceContext c2(t2, once, r2.Refs, r2.Tokens);
        for (RefId k = 0; k < r2.Refs.Refs.size(); ++k) {
            if (c2.Splice(k, r2.Refs.Refs[k].ValueId).empty()) continue;
            FAIL_CHECK(f.Relative, ": second splice at ref ", k, " changed bytes");
            break;
        }
    }
    MESSAGE("identity splices over ", files, " edited files");
}
