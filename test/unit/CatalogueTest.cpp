#include "syntax/Edit.h"
#include "syntax/Parser.h"
#include "syntax/Splice.h"
#include "unit/Syntax.h"

#include "doctest.h"

#include <string>

using namespace faustlens;
using namespace faustlens::test;

TEST_CASE("typed text is written without the blanks and comments around its expression, and declined unless it is one expression") {
    File f("process = hslider(\"gain\",0,0,1,0.1);");
    const RefId number = f.RefFor("0.1");
    for (const char *input : {"", "2 /*", "2 3", "2 +", "2; x = 3", "\"new\"", "\"unterminated", ")"}) {
        CAPTURE(input);
        CHECK_FALSE(f.Ed->Retext(number, input));
    }
    for (const char *input : {" \t2.5 \n", "2.5 // note", "/* a */ 2.5 /* b */", "(2.5)"}) {
        CAPTURE(input);
        const Edit e = f.Ed->Retext(number, input);
        REQUIRE(e);
        CHECK(f.Terms.Lexeme(e.Value) == "2.5");
        CHECK(f.After(e) == "process = hslider(\"gain\",0,0,1,2.5);");
    }
    CHECK(f.Ed->Retext(f.R.Refs.Root(), "x").Declined != nullptr);
}

TEST_CASE("deleting an equal stage retains the chosen sibling occurrence") {
    File f("process = (1 /*left*/) , (1 /*right*/);");
    const RefId root = f.RefFor("(1 /*left*/) , (1 /*right*/)");
    const auto kids = f.R.Refs.Children(root);
    const std::string out = f.After(f.Ed->Delete(kids[0]));
    const auto p = Parse(f.Terms, out);
    REQUIRE(p.Diags.empty());
    CHECK(out.find("(1 /*right*/)") != std::string::npos);
    CHECK(out.find("(1 /*left*/)") == std::string::npos);
    CHECK(ClauseBody(f.Terms, p.Root) == f.R.Refs.Refs[kids[1]].ValueId);
}

TEST_CASE("deleting inside a function argument preserves its argument boundary") {
    for (const char *source : {"process = f((_ <: _,_ : +));", "process = f((_ <: _,_ : +),0);"}) {
        File f(source);
        const RefId split = f.RefFor("_ <: _,_ : +");
        const Edit e = f.Ed->Delete(f.R.Refs.Children(split)[0]);
        const auto p = Parse(f.Terms, f.After(e));
        REQUIRE(p.Diags.empty());
        const ValueId call = ClauseBody(f.Terms, p.Root);
        CHECK(f.Terms.Children(call).size() == f.Terms.Children(ClauseBody(f.Terms, f.R.Root)).size());
        CHECK(f.Terms.Child(call, 1) == e.Value);
    }
}

TEST_CASE("insert into a sequence: `a : b` becomes `a : x : b`") {
    File f("process = a : b;");
    const ValueId x = f.Terms.MakeLeaf(Kind::Ident, f.Terms.InternStr("x"));
    CHECK(f.After(f.Ed->Compose(f.RefFor("a"), Kind::Seq, 0, Side::After, x)) == "process = a : x : b;");
    CHECK(f.After(f.Ed->Compose(f.RefFor("b"), Kind::Seq, 0, Side::After, x)) == "process = a : b : x;");
    CHECK(f.After(f.Ed->Compose(f.RefFor("a"), Kind::Seq, 0, Side::Before, x)) == "process = x : a : b;");
    CHECK(f.After(f.Ed->Compose(f.RefFor("b"), Kind::Seq, 0, Side::Before, x)) == "process = a : x : b;");
}

TEST_CASE("insert into a recursion: `~` folds the other way") {
    File f("process = a ~ b;");
    const ValueId x = f.Terms.MakeLeaf(Kind::Ident, f.Terms.InternStr("x"));
    CHECK(f.After(f.Ed->Compose(f.RefFor("b"), Kind::RecComp, 0, Side::After, x)) == "process = a ~ b ~ x;");
    CHECK(f.After(f.Ed->Compose(f.RefFor("a"), Kind::RecComp, 0, Side::After, x)) == "process = a ~ x ~ b;");
}

TEST_CASE("wrap a selection: the bare key press supplies `_`") {
    File f("process = a : b;");
    CHECK(f.After(f.Ed->Compose(f.RefFor("b"), Kind::Seq, 0, Side::After)) == "process = a : b : _;");
    CHECK(f.After(f.Ed->Compose(f.RefFor("b"), Kind::Par, 0, Side::After)) == "process = a : b,_;");
    CHECK(f.After(f.Ed->Compose(f.RefFor("a : b"), Kind::Par, 0, Side::After)) == "process = (a : b),_;");
    CHECK(f.After(f.Ed->Compose(f.RefFor("b"), Kind::Split, 0, Side::After)) == "process = a : (b <: _);");
    CHECK(f.After(f.Ed->Compose(f.RefFor("b"), Kind::Merge, uint8_t(MergeSpelling::Plus), Side::After)) == "process = a : (b +> _);");
}

TEST_CASE("the part that a composition adds is at its path in a parse of the composed text, and an edit that adds nothing has no path") {
    File f("process = a : (b , k);");
    // Return where the added part is written, with the text after the edit.
    const auto added = [&](const Edit &e) {
        std::string text = f.After(e);
        const ParseResult p = Parse(f.Terms, text);
        RefId at = p.Refs.Root();
        for (const uint32_t i : f.Ed->Added(e)) at = p.Refs.Children(at)[i];
        return text.insert(p.Refs.Refs[at].SpanBegin, "#");
    };
    CHECK(added(f.Ed->Compose(f.RefFor("a"), Kind::Seq, 0, Side::After)) == "process = a : #_ : (b , k);");
    CHECK(added(f.Ed->Compose(f.RefFor("a"), Kind::Seq, 0, Side::Before)) == "process = #_ : a : (b , k);");
    CHECK(added(f.Ed->Compose(f.RefFor("b , k"), Kind::Seq, 0, Side::After)) == "process = a : (b , k) : #_;");
    CHECK(added(f.Ed->Compose(f.RefFor("b"), Kind::Par, 0, Side::After)) == "process = a : b , #_ , k;");
    CHECK(added(f.Ed->Compose(f.RefFor("k"), Kind::RecComp, 0, Side::After)) == "process = a : (b , k ~ #_);");
    CHECK(
        added(f.Ed->Compose(f.RefFor("b"), Kind::Seq, 0, Side::After, f.Terms.MakeLeaf(Kind::Ident, f.Terms.InternStr("x")))) == "process = a : ((b : #x) , k);"
    );
    CHECK(f.Ed->Added(f.Ed->Delete(f.RefFor("b"))).empty());
    CHECK(f.Ed->Added(f.Ed->Compose(f.R.Refs.Root(), Kind::Seq, 0, Side::After)).empty());
}

TEST_CASE("a wrap keeps the comments in the stage it wraps") {
    File f("process = a /* keep */ : b;");
    CHECK(f.After(f.Ed->Compose(f.RefFor("b"), Kind::Seq, 0, Side::After)) == "process = a /* keep */ : b : _;");
}

TEST_CASE("delete a stage: the composition becomes its other operand") {
    File f("process = a : b : c;");
    CHECK(f.After(f.Ed->Delete(f.RefFor("b"))) == "process = a : c;");
    CHECK(f.After(f.Ed->Delete(f.RefFor("a"))) == "process = b : c;");
    CHECK(f.After(f.Ed->Delete(f.RefFor("b : c"))) == "process = a;");
}

TEST_CASE("delete is declined where no composition holds the stage") {
    File f("process = a : b;\nfoo = 1;\n");
    CHECK(f.Ed->Delete(f.R.Refs.Root()).Declined != nullptr);
    CHECK(f.Ed->Delete(f.RefFor("a : b")).Declined != nullptr);
    CHECK(f.Ed->Delete(f.RefFor("1")).Declined != nullptr);
}

TEST_CASE("change a literal: the siblings are never reprinted") {
    File f("process = hslider(\"gain\", 0, /* lo */ 0, 1, 0.1);");
    CHECK(f.After(f.Ed->Retext(f.RefFor("0.1"), "0.01")) == "process = hslider(\"gain\", 0, /* lo */ 0, 1, 0.01);");
    const Edit e = f.Ed->Retext(f.RefFor("1"), "1.5");
    CHECK(f.Terms.KindOf(e.Value) == Kind::Real);
    CHECK(f.After(e) == "process = hslider(\"gain\", 0, /* lo */ 0, 1.5, 0.1);");
}

TEST_CASE("typed text replaces a stage as it is written, and the text of the stage itself changes nothing") {
    File f("process = hslider(\"gain\", 0, /* lo */ 0, 1, 0.1) : foo;");
    const RefId slider = f.RefFor("hslider(\"gain\", 0, /* lo */ 0, 1, 0.1)");
    CHECK(f.After(f.Ed->Retext(slider, "vslider(\"level\",0,  0, 1, 0.1)")) == "process = vslider(\"level\",0,  0, 1, 0.1) : foo;");
    CHECK(f.Ctx->Splice(f.Ed->Retext(slider, "hslider(\"gain\", 0, /* lo */ 0, 1, 0.1)")).empty());
    CHECK(f.After(f.Ed->Retext(f.RefFor("0.1"), "-1")) == "process = hslider(\"gain\", 0, /* lo */ 0, 1, -1) : foo;");
    CHECK(
        f.After(f.Ed->Retext(f.RefFor("foo"), "fi.lowpass(2, 1000) /* cut */ : *(0.5)")) ==
        "process = hslider(\"gain\", 0, /* lo */ 0, 1, 0.1) : fi.lowpass(2, 1000) /* cut */ : *(0.5);"
    );
    CHECK(f.After(f.Ed->Retext(f.RefFor("foo"), "a // one\n  : b")) == "process = hslider(\"gain\", 0, /* lo */ 0, 1, 0.1) : a // one\n  : b;");
}

TEST_CASE("typed text gets parentheses only where its place needs them, and is kept apart from the tokens beside it") {
    File f("process = a, (x : y), f(b) :k;");
    CHECK(f.After(f.Ed->Retext(f.RefFor("a"), "p : q")) == "process = (p : q), (x : y), f(b) :k;");
    CHECK(f.After(f.Ed->Retext(f.RefFor("a"), "(p : q)")) == "process = (p : q), (x : y), f(b) :k;");
    CHECK(f.After(f.Ed->Retext(f.RefFor("a"), "p ~ q")) == "process = p ~ q, (x : y), f(b) :k;");
    CHECK(f.After(f.Ed->Retext(f.RefFor("x : y"), "z")) == "process = a, z, f(b) :k;");
    CHECK(f.After(f.Ed->Retext(f.RefFor("x : y"), "x : z")) == "process = a, (x : z), f(b) :k;");
    {
        // Parentheses that stay keep what they have beside the expression. Those that are not needed go with it.
        File lines("process = a, ( // two\n    x : y\n);");
        CHECK(lines.After(lines.Ed->Retext(lines.RefFor("x : y"), "x\n    : z")) == "process = a, ( // two\n    x\n    : z\n);");
        CHECK(lines.After(lines.Ed->Retext(lines.RefFor("x : y"), "z")) == "process = a, z;");
    }
    CHECK(f.Ctx->Splice(f.Ed->Retext(f.RefFor("x : y"), "x : y")).empty());
    CHECK(f.After(f.Ed->Retext(f.RefFor("b"), "p, q")) == "process = a, (x : y), f((p, q)) :k;");
    CHECK(f.After(f.Ed->Retext(f.RefFor("b"), "p : q")) == "process = a, (x : y), f(p : q) :k;");
    CHECK(f.After(f.Ed->Retext(f.RefFor("k"), ">(0)")) == "process = a, (x : y), f(b) : >(0);");
    CHECK(f.After(f.Ed->Retext(f.RefFor("f"), "g : h")) == "process = a, (x : y), (g : h)(b) :k;");
}

TEST_CASE("a waveform's numbers carry their sign, and take no stage") {
    File f("process = waveform{0, -1, 2};");
    CHECK(f.After(f.Ed->Retext(f.RefFor("2"), " -3 ")) == "process = waveform{0, -1, -3};");
    CHECK(f.Ed->Retext(f.RefFor("2"), "x").Declined != nullptr);
    // Waveform value lists permit numeric literals only.
    CHECK(f.Ed->Compose(f.RefFor("2"), Kind::Seq, 0, Side::After).Declined != nullptr);
}

TEST_CASE("rewire a route: one pair added and taken back out") {
    File f("process = route(2, 2, 1, 1, 2, 2);");
    const RefId route = f.RefFor("route(2, 2, 1, 1, 2, 2)");
    CHECK(f.After(f.Ed->Connect(route, 1, 2)) == "process = route(2, 2, 1, 1, 2, 2, 1, 2);");
    CHECK(f.After(f.Ed->Disconnect(route, 1, 1)) == "process = route(2, 2, 2, 2);");
    CHECK(f.After(f.Ed->Connect(route, 2, 2)) == f.Src);
    CHECK(f.Ed->Disconnect(route, 3, 3).Declined != nullptr);
}

TEST_CASE("rewire the last pair out, and the route loses its entries") {
    File f("process = route(2, 2, 1, 1);");
    const RefId route = f.RefFor("route(2, 2, 1, 1)");
    CHECK(f.After(f.Ed->Disconnect(route, 1, 1)) == "process = route(2, 2);");
}

TEST_CASE("rewire a route that has no entries yet") {
    File f("process = route(2, 2);");
    CHECK(f.After(f.Ed->Connect(f.RefFor("route(2, 2)"), 1, 1)) == "process = route(2, 2, 1, 1);");
}
