#include "syntax/Splice.h"
#include "syntax/Parser.h"
#include "unit/Syntax.h"

#include "doctest.h"

#include <string>

using namespace faustlens;
using namespace faustlens::test;

TEST_CASE("moved comments are not also salvaged at their old location") {
    File f("process = (1 /*A*/) , (2 /*B*/);");
    const RefId root = f.RefFor("(1 /*A*/) , (2 /*B*/)");
    const auto kids = f.R.Refs.Children(root);
    const ValueId swapped = f.Terms.Make(Kind::Par, {f.R.Refs.Refs[kids[1]].ValueId, f.R.Refs.Refs[kids[0]].ValueId});
    for (bool explicit_links : {false, true}) {
        const Edit edit{root, swapped, nullptr, {{{0}, kids[1]}, {{1}, kids[0]}}};
        const auto script = explicit_links ? f.Ctx->Splice(edit) : f.Ctx->Splice(root, swapped);
        const std::string out = ApplyScript(f.Src, script);
        CAPTURE(out);
        CHECK(out == "process = (2 /*B*/) , (1 /*A*/);");
    }
}

TEST_CASE("links distinguish a swap and a copy even when all values are equal") {
    File f("process = (1 /*A*/) , (1 /*B*/);");
    const RefId root = f.RefFor("(1 /*A*/) , (1 /*B*/)");
    const auto kids = f.R.Refs.Children(root);
    const ValueId value = f.R.Refs.Refs[root].ValueId;
    CHECK(f.After({root, value, nullptr, {{{0}, kids[1]}, {{1}, kids[0]}}}) == "process = (1 /*B*/) , (1 /*A*/);");
    const std::string copied = f.After({root, value, nullptr, {{{0}, kids[0]}, {{1}, kids[0]}}});
    const size_t first = copied.find("(1 /*A*/)");
    REQUIRE(first != std::string::npos);
    CHECK(copied.find("(1 /*A*/)", first + 1) != std::string::npos);
    CHECK(copied.find("/*B*/") != std::string::npos);
}

namespace {

ValueId InsertStage(File &f, RefId seq) {
    const ValueId v = f.R.Refs.Refs[seq].ValueId;
    const ValueId x = f.Terms.MakeLeaf(Kind::Ident, f.Terms.InternStr("x"));
    const ValueId inner[] = {x, f.Terms.Child(v, 1)};
    const ValueId outer[] = {f.Terms.Child(v, 0), f.Terms.Make(Kind::Seq, inner)};
    return f.Terms.Make(Kind::Seq, outer);
}

} // namespace

TEST_CASE("Hippocraticness: an identity edit is byte-identical") {
    File f("process = a /* keep */ : (b : c);   // trailing\n");
    for (RefId i = 0; i < f.R.Refs.Refs.size(); ++i) {
        CAPTURE(i);
        CHECK(f.ScriptFor(i, f.R.Refs.Refs[i].ValueId).empty());
    }
}

TEST_CASE("an inserted stage leaves each comment on the side it was written on") {
    for (const auto &[stage, spliced] : {
             std::pair{"a : b", "a : x : b"},
             {"a /* about a */ : b", "a /* about a */ : x : b"},
             {"a : /* about b */ b", "a : x : /* about b */ b"},
             {"a /*one*/ : /*two*/ b", "a /*one*/ : x : /*two*/ b"},
             // A line comment brings its own newline, or it would swallow what follows.
             {"a // about a\n : b", "a // about a\n : x\n : b"},
         }) {
        CAPTURE(stage);
        File f(std::format("process = {};", stage));
        const RefId seq = f.RefFor(stage);
        const ValueId inserted = InsertStage(f, seq);
        CHECK(f.SpliceTo(seq, inserted) == std::format("process = {};", spliced));
        // The operands stay where they are, so one replacement is enough.
        CHECK(f.ScriptFor(seq, inserted).size() == 1);
    }
}

TEST_CASE("comment salvage, the cases the corpus does not reach") {
    SUBCASE("a comment inside a deleted stage is salvaged rather than dropped") {
        File f("process = a : /*about b*/ b : c;");
        const RefId seq = f.RefFor("a : /*about b*/ b : c");
        const ValueId v = f.R.Refs.Refs[seq].ValueId;
        const ValueId kids[] = {f.Terms.Child(v, 0), f.Terms.Child(f.Terms.Child(v, 1), 1)};
        const std::string out = f.SpliceTo(seq, f.Terms.Make(Kind::Seq, kids));
        CAPTURE(out);
        CHECK(out.find("/*about b*/") != std::string::npos);
        CHECK(out.find(" b ") == std::string::npos);
    }
    SUBCASE("a comment between two arguments survives an argument rewrite") {
        File f("process = g(a, /*second*/ b);");
        const RefId apply = f.RefFor("g(a, /*second*/ b)");
        const ValueId v = f.R.Refs.Refs[apply].ValueId;
        const ValueId z = f.Terms.MakeLeaf(Kind::Ident, f.Terms.InternStr("z"));
        const ValueId kids[] = {f.Terms.Child(v, 0), z, f.Terms.Child(v, 2)};
        const std::string out = f.SpliceTo(apply, f.Terms.Make(Kind::Apply, kids));
        CAPTURE(out);
        CHECK(out.find("/*second*/") != std::string::npos);
        CHECK(out.find('z') != std::string::npos);
    }
    SUBCASE("a comment in an untouched region is not salvaged, it is simply kept") {
        File f("process = a /*keep*/ : b : c;");
        const RefId inner = f.RefFor("b : c");
        const ValueId v = f.R.Refs.Refs[inner].ValueId;
        const ValueId x = f.Terms.MakeLeaf(Kind::Ident, f.Terms.InternStr("x"));
        const ValueId kids[] = {x, f.Terms.Child(v, 1)};
        CHECK(f.SpliceTo(inner, f.Terms.Make(Kind::Seq, kids)) == "process = a /*keep*/ : x : c;");
    }
}

TEST_CASE("a moved subtree is retained rather than reprinted") {
    File f("process = a /*L*/ : b;");
    const RefId seq = f.RefFor("a /*L*/ : b");
    const ValueId v = f.R.Refs.Refs[seq].ValueId;
    const ValueId swapped = f.Terms.Make(Kind::Seq, {f.Terms.Child(v, 1), f.Terms.Child(v, 0)});
    const std::string out = f.SpliceTo(seq, swapped);
    CHECK(out.find('b') < out.find('a'));
}

TEST_CASE("the script stays inside the target span") {
    File f("outside = zzz;\nprocess = a : b;");
    const RefId seq = f.RefFor("a : b");
    RefId zzz = NoRef;
    for (RefId i = 0; i < f.R.Refs.Refs.size(); ++i)
        if (f.Terms.KindOf(f.R.Refs.Refs[i].ValueId) == Kind::Ident && f.Terms.Lexeme(f.R.Refs.Refs[i].ValueId) == "zzz") zzz = i;
    REQUIRE(zzz != NoRef);

    const TermRef &t = f.R.Refs.Refs[seq];
    for (const Replacement &rep : f.ScriptFor(seq, f.R.Refs.Refs[zzz].ValueId)) {
        CHECK(rep.Begin >= t.OuterBegin);
        CHECK(rep.End <= t.OuterEnd);
    }
    CHECK(f.SpliceTo(seq, f.R.Refs.Refs[zzz].ValueId) == "outside = zzz;\nprocess = zzz;");
}

TEST_CASE("an identity edit on a ref carrying an outer span reprints nothing") {
    // Retain outer spans to preserve parentheses on identity edits.
    File f("process = (a : b) : c;");
    for (RefId i = 0; i < f.R.Refs.Refs.size(); ++i) {
        const TermRef &t = f.R.Refs.Refs[i];
        if (t.OuterBegin == t.SpanBegin && t.OuterEnd == t.SpanEnd) continue;
        CAPTURE(i);
        CHECK(f.ScriptFor(i, t.ValueId).empty());
    }
}

TEST_CASE("an edit after a syntax error still parenthesizes what it moves") {
    Terms t;
    const std::string src = "a = f(1, 2, ?;\nprocess = (x,y : h) : g(z);\n";
    const ParseResult r = Parse(t, src);
    REQUIRE_FALSE(r.Diags.empty());
    const SpliceContext ctx(t, src, r.Refs, r.Tokens);
    CHECK(ctx.Ctxs.size() == r.Refs.Refs.size());
    const auto innermost = [&](std::string_view needle) { return r.Refs.Chain(uint32_t(src.find(needle)))[0]; };
    CHECK(ApplyScript(src, ctx.Splice(innermost("z"), r.Refs.Refs[innermost(": h")].ValueId)) == "a = f(1, 2, ?;\nprocess = (x,y : h) : g((x,y) : h);\n");
}

TEST_CASE("a seam that would fuse tokens gets a space") {
    File f("process = 3 . name;");
    const RefId access = f.RefFor("3 . name");
    const std::string out = f.SpliceTo(access, f.R.Refs.Refs[access].ValueId);
    CHECK(out == f.Src);

    // Prevent token fusion between 3 and .name.
    File g("process = 3.5 . name;");
    const RefId a2 = g.RefFor("3.5 . name");
    const ValueId three = g.Terms.MakeLeaf(Kind::Int, g.Terms.InternStr("3"));
    const ValueId kids[] = {three};
    const ValueId rebuilt = g.Terms.Make(Kind::Access, 0, g.Terms.Get(g.R.Refs.Refs[a2].ValueId).Payload, 0, kids);
    const std::string spliced = g.SpliceTo(a2, rebuilt);
    CAPTURE(spliced);
    Terms check;
    const ParseResult reparsed = Parse(check, spliced);
    CHECK(reparsed.Diags.empty());
    CHECK(spliced.find("3 .") != std::string::npos);
}

TEST_CASE("an operator keeps its spacing when an operand is replaced") {
    File f("process = a  ,  b;");
    const RefId par = f.RefFor("a  ,  b");
    const ValueId v = f.R.Refs.Refs[par].ValueId;
    const ValueId x = f.Terms.MakeLeaf(Kind::Ident, f.Terms.InternStr("x"));
    const ValueId rewritten = f.Terms.Make(Kind::Par, {f.Terms.Child(v, 0), x});

    CHECK(f.SpliceTo(par, rewritten) == "process = a  ,  x;");
}

namespace {

std::string Compose(const std::string &src, const std::string &stage, Kind kind, Side side = Side::After) {
    File f(src);
    const Edit edit = EditContext(f.Terms, f.R.Refs).Compose(f.RefFor(stage), kind, 0, side, f.Terms.MakeLeaf(Kind::Ident, f.Terms.InternStr("x")));
    const EditScript script = f.Ctx->Splice(edit);
    // An added stage only adds text.
    for (const auto &r : script) CHECK(r.Begin == r.End);
    return ApplyScript(src, script);
}

} // namespace

TEST_CASE("an inserted stage is laid out like its neighbours") {
    SUBCASE("operators leading their lines") {
        const std::string src = "process =\n    a1 // one\n    : b1\n    : c1;\n";
        CHECK(Compose(src, "a1", Kind::Seq) == "process =\n    a1 // one\n    : x\n    : b1\n    : c1;\n");
        CHECK(Compose(src, "b1", Kind::Seq) == "process =\n    a1 // one\n    : b1\n    : x\n    : c1;\n");
        CHECK(Compose(src, "c1", Kind::Seq) == "process =\n    a1 // one\n    : b1\n    : c1\n    : x;\n");
        CHECK(Compose(src, "a1", Kind::Seq, Side::Before) == "process =\n    x\n    : a1 // one\n    : b1\n    : c1;\n");
        CHECK(Compose(src, "b1", Kind::Par) == "process =\n    a1 // one\n    : b1,x\n    : c1;\n");
    }
    SUBCASE("operators ending their lines") {
        const std::string src = "process =\n    a1, // one\n    b1, // two\n    c1;\n";
        CHECK(Compose(src, "a1", Kind::Par) == "process =\n    a1, // one\n    x,\n    b1, // two\n    c1;\n");
        CHECK(Compose(src, "b1", Kind::Par) == "process =\n    a1, // one\n    b1, // two\n    x,\n    c1;\n");
        CHECK(Compose(src, "c1", Kind::Par) == "process =\n    a1, // one\n    b1, // two\n    c1,\n    x;\n");
        CHECK(Compose(src, "b1", Kind::Seq) == "process =\n    a1, // one\n    (b1 : x), // two\n    c1;\n");
    }
    SUBCASE("a left-associative operator") {
        const std::string src = "process =\n    a1\n    ~ b1\n    ~ c1;\n";
        CHECK(Compose(src, "b1", Kind::RecComp) == "process =\n    a1\n    ~ b1\n    ~ x\n    ~ c1;\n");
        CHECK(Compose(src, "a1", Kind::RecComp, Side::Before) == "process =\n    x\n    ~ a1\n    ~ b1\n    ~ c1;\n");
    }
    SUBCASE("comments above a stage stay with it") {
        const std::string src = "process =\n    a1,\n    // about b\n    b1;\n";
        CHECK(Compose(src, "a1", Kind::Par) == "process =\n    a1,\n    x,\n    // about b\n    b1;\n");
        CHECK(Compose("process = a1 : /* about b */ b1;", "a1", Kind::Seq) == "process = a1 : x : /* about b */ b1;");
    }
    SUBCASE("on one line") {
        CHECK(Compose("process = a1:b1;", "a1", Kind::Seq) == "process = a1:x:b1;");
        CHECK(Compose("process = a1 , b1;", "b1", Kind::Par) == "process = a1 , b1 , x;");
        CHECK(Compose("process = a1 , b1;", "b1", Kind::Seq) == "process = a1 , (b1 : x);");
        CHECK(Compose("process = a1;", "a1", Kind::Seq) == "process = a1 : x;");
    }
}

TEST_CASE("removing a stage keeps the indentation after a comment") {
    File f("process =\n    a1, // one\n    b1, // two\n    c1;\n");
    const Edit edit = EditContext(f.Terms, f.R.Refs).Delete(f.RefFor("b1"));
    CHECK(f.After(edit) == "process =\n    a1, // one\n    // two\n    c1;\n");
}
