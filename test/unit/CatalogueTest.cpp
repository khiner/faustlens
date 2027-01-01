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

namespace {

// Return a program after one of its stages is extracted as `x`.
std::string Extracted(const char *source, std::string_view stage) {
    File f(source);
    return f.After(f.Ed->Extract(f.RefFor(stage), "x"));
}

// Return why an extraction is declined, or nothing when it is not.
std::string Declined(const char *source, std::string_view stage, std::string_view identifier) {
    File f(source);
    const Edit e = f.Ed->Extract(f.RefFor(stage), identifier);
    return e ? "" : e.Declined;
}

} // namespace

TEST_CASE("an extracted stage is defined in a new `with`, which is on lines of its own when its definition begins a line") {
    CHECK(Extracted("process = a : b;", "a") == "process = x : b\nwith {\n    x = a;\n};");
    CHECK(Extracted("process = a : b;", "a : b") == "process = x\nwith {\n    x = a : b;\n};");
    CHECK(Extracted("process =\n    a : b; // done", "b") == "process =\n    a : x\nwith {\n    x = b;\n}; // done");
    CHECK(Extracted("process = p with { p = a : b; };", "b") == "process = p with { p = a : x with { x = b; }; };");
    CHECK(Extracted("process = p\nwith {\n    p = a : b;\n};", "b") == "process = p\nwith {\n    p = a : x\n    with {\n        x = b;\n    };\n};");
    CHECK(Extracted("process = y letrec { 'y = a : b; };", "a") == "process = y letrec { 'y = x : b with { x = a; }; };");
    // A rule of a `case` gets a `with` as a definition does, which sees what the patterns of the rule bind.
    CHECK(Extracted("f = case { (a, 0) => a; (-a, (b, c)) => a * c; };", "a * c") == "f = case { (a, 0) => a; (-a, (b, c)) => x with { x = a * c; }; };");
    CHECK(Extracted("f = case {\n    (a) => a : b;\n};", "b") == "f = case {\n    (a) => a : x\n    with {\n        x = b;\n    };\n};");
    CHECK(
        Extracted("f = case { (a) => par(i, 2, a + i) with { k = 1; }; };", "a + i") == "f = case { (a) => par(i, 2, x(i)) with { k = 1; x(i) = a + i; }; };"
    );
    // The new lines end as the lines of the source do, and begin with tabs where lines of the source do.
    CHECK(Extracted("process = a : b;\r\nb = _;\r\n", "a") == "process = x : b\r\nwith {\r\n    x = a;\r\n};\r\nb = _;\r\n");
    CHECK(Extracted("process = p\nwith {\n\tp = a : b;\n};", "b") == "process = p\nwith {\n\tp = a : x\n\twith {\n\t\tx = b;\n\t};\n};");
    CHECK(Extracted("process = a : b with { b = 2; // two\r\n};", "a") == "process = x : b with { b = 2; // two\r\n x = a;\r\n};");
}

TEST_CASE("an extracted stage is defined after the last definition of the `with` around it, as far from it as that one is from what precedes it") {
    CHECK(Extracted("process = a : b with { b = 2; };", "a") == "process = x : b with { b = 2; x = a; };");
    CHECK(Extracted("process = a : b with {b = 2;};", "a") == "process = x : b with {b = 2;x = a;};");
    CHECK(Extracted("process = a : b\nwith {\n    c = 1;\n\n    b = 2;\n};", "a") == "process = x : b\nwith {\n    c = 1;\n\n    b = 2;\n\n    x = a;\n};");
    CHECK(Extracted("process = hgroup(\"g\", a : b) with {};", "a") == "process = hgroup(\"g\", x : b) with { x = a; };");
    // The comments on the line of the last definition stay with it.
    CHECK(Extracted("process = a : b\nwith {\n    b = 2; // two\n};", "a") == "process = x : b\nwith {\n    b = 2; // two\n    x = a;\n};");
    CHECK(Extracted("process = a : b with { b = 2; /* two */ };", "a") == "process = x : b with { b = 2; /* two */ x = a; };");
    CHECK(Extracted("process = a : b with { b = 2; // two\n};", "a") == "process = x : b with { b = 2; // two\n x = a;\n};");
    CHECK(Extracted("process = a : b\nwith {\n    b = 2;\n    // end\n};", "a") == "process = x : b\nwith {\n    b = 2;\n    x = a;\n    // end\n};");
}

TEST_CASE("an extracted stage keeps its comments and the layout of its lines, and loses the parentheses that only hold it") {
    CHECK(Extracted("process = (a : b) : c;", "a : b") == "process = x : c\nwith {\n    x = a : b;\n};");
    CHECK(Extracted("process = ( a /* one */ : b ) : c;", "a /* one */ : b") == "process = x : c\nwith {\n    x = a /* one */ : b;\n};");
    CHECK(Extracted("process = ( // one\n a : b) : c;", "a : b") == "process = x : c\nwith {\n    x = ( // one\n     a : b);\n};");
    CHECK(Extracted("process = (a : b /* one */) : c;", "a : b") == "process = x : c\nwith {\n    x = (a : b /* one */);\n};");
    // A later line begins as far in as the definition, plus what it had more than the line of the stage.
    CHECK(Extracted("process = a : (b\n    : c)\nwith {\n    d = 1;\n};", "b\n    : c") == "process = a : x\nwith {\n    d = 1;\n    x = b\n        : c;\n};");
    CHECK(
        Extracted("process = p\nwith {\n    p = a : (b\n  : c);\n};", "b\n  : c") ==
        "process = p\nwith {\n    p = a : x\n    with {\n        x = b\n        : c;\n    };\n};"
    );
    // Each later line of the stage begins as far in from its definition as it did from the line that the stage was on.
    CHECK(Extracted("process = a : (b\n\n    : c);", "b\n\n    : c") == "process = a : x\nwith {\n    x = b\n\n        : c;\n};");
    // A line that begins inside a string is part of the string.
    CHECK(
        Extracted("process = a : vgroup(\"one\ntwo\",\nb);", "vgroup(\"one\ntwo\",\nb)") == "process = a : x\nwith {\n    x = vgroup(\"one\ntwo\",\n    b);\n};"
    );
    CHECK(
        Extracted(
            "process = p\nwith {\n    p = hgroup(\"g\",\n        a\n            : b\n\n            : c);\n    q = 1;\n};",
            "a\n            : b\n\n            : c"
        ) == "process = p\nwith {\n    p = hgroup(\"g\",\n        x)\n    with {\n        x = a\n            : b\n\n            : c;\n    };\n    q = 1;\n};"
    );
    CHECK(
        Extracted("process = p with {\n\tp = f(\n\t\ta,\n\t\tb);\n};", "f(\n\t\ta,\n\t\tb)") ==
        "process = p with {\n\tp = x\n\twith {\n\t\tx = f(\n\t\t\ta,\n\t\t\tb);\n\t};\n};"
    );
}

TEST_CASE("an extracted stage takes as parameters the names that it uses and that are bound between it and its definition") {
    CHECK(Extracted("process = par(i, 4, f(i) : g);", "f(i) : g") == "process = par(i, 4, x(i))\nwith {\n    x(i) = f(i) : g;\n};");
    CHECK(Extracted("process = par(i, 4, f(i) : g);", "g") == "process = par(i, 4, f(i) : x)\nwith {\n    x = g;\n};");
    CHECK(Extracted("f(i) = par(i, i + 1, g);", "i + 1") == "f(i) = par(i, x, g)\nwith {\n    x = i + 1;\n};");
    CHECK(Extracted("process = par(i, 2, par(i, 3, -i));", "-i") == "process = par(i, 2, par(i, 3, x(i)))\nwith {\n    x(i) = -i;\n};");
    CHECK(
        Extracted("process = par(i, 2, \\(j, k).(-k : f(i)));", "-k : f(i)") == "process = par(i, 2, \\(j, k).(x(i,k)))\nwith {\n    x(i,k) = -k : f(i);\n};"
    );
    CHECK(
        Extracted("process = \\(j, k).(par(i, 2, -k : f(i)));", "-k : f(i)") == "process = \\(j, k).(par(i, 2, x(k,i)))\nwith {\n    x(k,i) = -k : f(i);\n};"
    );
    // An environment looks up a member that it does not define around where it is written.
    CHECK(
        Extracted("process = par(i, 2, environment { y = 1; }.i);", "environment { y = 1; }.i") ==
        "process = par(i, 2, x(i))\nwith {\n    x(i) = environment { y = 1; }.i;\n};"
    );
    CHECK(Extracted("process = par(i, 2, \\(e).(e.i)(a));", "e.i") == "process = par(i, 2, \\(e).(x(e))(a))\nwith {\n    x(e) = e.i;\n};");
    CHECK(
        Extracted("process = par(i, 2, par(j, 2, hslider(\"gain %2j\", 0, 0, 1, 0.1)));", "hslider(\"gain %2j\", 0, 0, 1, 0.1)") ==
        "process = par(i, 2, par(j, 2, x(j)))\nwith {\n    x(j) = hslider(\"gain %2j\", 0, 0, 1, 0.1);\n};"
    );
    CHECK(
        Extracted("process = par(i, 2, [\"gain %i\" : * -> g]);", "[\"gain %i\" : * -> g]") ==
        "process = par(i, 2, x(i))\nwith {\n    x(i) = [\"gain %i\" : * -> g];\n};"
    );
    // A `with` is inside its definition, and sees the parameters of that.
    // A label that reads `index` does not read `i`.
    CHECK(
        Extracted("process = par(i, 2, hslider(\"g %index\", 0, 0, 1, 0.1));", "hslider(\"g %index\", 0, 0, 1, 0.1)") ==
        "process = par(i, 2, x)\nwith {\n    x = hslider(\"g %index\", 0, 0, 1, 0.1);\n};"
    );
    CHECK(Extracted("f(n) = n : a;", "n : a") == "f(n) = x\nwith {\n    x = n : a;\n};");
    CHECK(Extracted("f(n) = par(n, 2, -n) : a with { a = 1; };", "-n") == "f(n) = par(n, 2, x(n)) : a with { a = 1; x(n) = -n; };");
}

TEST_CASE("an extraction is declined for a word that is not a new identifier, and for what is not a stage of a definition") {
    const char *source = "f(n) = a : par(i, 2, b) : vgroup(\"%3z%{k}\", d) with { c = waveform{1, 2}; h = case { (0) => m; }; };";
    for (const char *word : {"", "2", "a b", "c.d", "+", "_", "\"c\""}) CHECK(Declined(source, "a", word) == "this is not an identifier");
    for (const char *word : {"par", "sin", "with"}) CHECK(Declined(source, "a", word) == "this is a keyword");
    // The `with` defines `c`, its expression uses `a`, a label reads `z` and `k`, a definition uses `m`, and `i` is bound around `b`.
    for (const char *word : {"c", "a", "z", "k", "m"}) CHECK(Declined(source, "d", word) == "this identifier is already used here");
    CHECK(Declined(source, "b", "i") == "this identifier is already used here");
    CHECK(Declined(source, "a", "i") == "");
    CHECK(Declined(source, "a", " e ") == "");
    CHECK(Declined(source, "n", "e") == "this is part of a pattern");
    CHECK(Declined(source, "0", "e") == "this is part of a pattern");
    CHECK(Declined(source, "1", "e") == "a waveform holds numbers, not stages");
    File f(source);
    CHECK(std::string(f.Ed->Extract(f.R.Refs.Root(), "e").Declined) == "not an expression");

    // A definition that gets a `with` must not use the identifier as a parameter either.
    CHECK(Declined("f(n) = a : b;", "a", "n") == "this identifier is already used here");
    // A `with` inside a pattern is part of the pattern.
    CHECK(Declined("f((p with { b = 1; })) = c;", "p", "e") == "this is part of a pattern");
    CHECK(Declined("f = case { ((p with { b = 1; })) => c; };", "p", "e") == "this is part of a pattern");
    // An environment that is written where the definition would be looks up `h.x` there, wherever the access is written.
    CHECK(Declined("h = e with { e = environment { y = 1; }; };\nprocess = h.x : a;", "e", "x") == "this identifier is already used here");
    CHECK(Declined("h = e with { e = environment { y = 1; }; };\nprocess = h.x : a;", "e", "y") == "");
    CHECK(Declined("h = e with { e = environment { y = 1; }; };\nprocess = h.x : a;", "a", "x") == "");
    // What a `letrec` defines recursively is seen in the expression before it, and is not passed as an argument.
    CHECK(Declined("process = a letrec { 'y = b; where w = 3; };", "a", "y") == "this identifier is already used here");
    CHECK(Declined("process = a letrec { 'y = b; where w = 3; };", "a", "w") == "");
    CHECK(Declined("process = y : a letrec { 'y = b; where w = 3; };", "y : a", "e") == "this uses what a `letrec` or a `[...]` defines");
    CHECK(Declined("process = w : a letrec { 'y = b; where w = 3; };", "w : a", "e") == "");
    // What a `[...]` defines replaces a definition of the same identifier in the scope of the value that it modifies.
    CHECK(Declined("f = \\(c).(c + d);\nprocess = f[k = 5;];", "c + d", "k") == "this identifier is already used here");
    CHECK(Declined("f = \\(c).(c + d);\nprocess = f[k = 5;];", "c + d", "e") == "");
    CHECK(Declined("f = \\(b).(\\(c).(c + k));\nprocess = f(1)[k = 5;];", "c + k", "e") == "this uses what a `letrec` or a `[...]` defines");
    CHECK(Declined("f = \\(c).(c + d);\ng = f : a;\nprocess = f[k = 5;], g;", "f : a", "e") == "");
    // A definition is not written beside a malformed one.
    Terms terms;
    const ParseResult open = Parse(terms, "process = a : b with { b = 2; c = };");
    const auto head = std::ranges::find_if(open.Refs.Refs, [&](const TermRef &r) { return terms.KindOf(r.ValueId) == Kind::Seq; });
    CHECK(std::string(EditContext(terms, open.Refs).Extract(RefId(head - open.Refs.Refs.begin()), "e").Declined) == "a definition here does not parse");

    const ParseResult alone = ParseExpression(f.Terms, "a : b");
    CHECK(std::string(EditContext(f.Terms, alone.Refs).Extract(alone.Refs.Root(), "e").Declined) == "no definition holds this");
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

TEST_CASE("typed text gets the parentheses that its place needs in an incomplete item too") {
    const auto retyped = [](const char *src, std::string_view stage, std::string_view text) {
        File f(src, /*parses=*/false);
        return f.After(f.Ed->Retext(f.RefFor(stage), text));
    };
    CHECK(retyped("g = 1;\nprocess = a * b", "b", "c + d") == "g = 1;\nprocess = a * (c + d)");
    CHECK(retyped("process = f(a, b", "b", "c, d") == "process = f(a, (c, d)");
    CHECK(retyped("process = a with { x = b * k\n};", "k", "d : e") == "process = a with { x = b * (d : e)\n};");
}

TEST_CASE("typed text gets parentheses only where its place needs them, and is kept apart from the tokens beside it") {
    File f("process = a, (x : y), f(b) :k;");
    CHECK(f.After(f.Ed->Retext(f.RefFor("a"), "p : q")) == "process = (p : q), (x : y), f(b) :k;");
    CHECK(f.After(f.Ed->Retext(f.RefFor("a"), "(p : q)")) == "process = (p : q), (x : y), f(b) :k;");
    CHECK(f.After(f.Ed->Retext(f.RefFor("a"), "p ~ q")) == "process = p ~ q, (x : y), f(b) :k;");
    CHECK(f.After(f.Ed->Retext(f.RefFor("x : y"), "z")) == "process = a, z, f(b) :k;");
    CHECK(f.After(f.Ed->Retext(f.RefFor("x : y"), "x : z")) == "process = a, (x : z), f(b) :k;");
    {
        // Parentheses that stay keep what they have beside the expression. Unneeded ones go with it.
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

TEST_CASE("rewire an empty route") {
    File f("process = route(2, 2);");
    CHECK(f.After(f.Ed->Connect(f.RefFor("route(2, 2)"), 1, 1)) == "process = route(2, 2, 1, 1);");
}
