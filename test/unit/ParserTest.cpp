#include "syntax/Parser.h"
#include "syntax/Printer.h"
#include "unit/Syntax.h"

#include "doctest.h"

#include <format>
#include <string>

using namespace faustlens;
using namespace faustlens::test;

namespace {

std::string BodyShape(std::string_view expr) {
    static Terms terms;
    const std::string src = std::format("process = {};", expr);
    const ParseResult r = Parse(terms, src);
    REQUIRE(r.Diags.empty());
    return Shape(terms, ClauseBody(terms, r.Root));
}

} // namespace

TEST_CASE("precedence and associativity, from the one table the printer also reads") {
    CHECK(BodyShape("a : b : c") == "Seq[Ident(a) Seq[Ident(b) Ident(c)]]");
    CHECK(BodyShape("a , b , c") == "Par[Ident(a) Par[Ident(b) Ident(c)]]");
    CHECK(BodyShape("a ~ b ~ c") == "RecComp[RecComp[Ident(a) Ident(b)] Ident(c)]");
    CHECK(BodyShape("a+b+c") == "BinOp(+)[BinOp(+)[Ident(a) Ident(b)] Ident(c)]");
    CHECK(BodyShape("a : b , c") == "Seq[Ident(a) Par[Ident(b) Ident(c)]]");
    CHECK(BodyShape("a , b ~ c") == "Par[Ident(a) RecComp[Ident(b) Ident(c)]]");
    CHECK(BodyShape("a <: b : c") == "Split[Ident(a) Seq[Ident(b) Ident(c)]]");
    CHECK(BodyShape("a+b*c") == "BinOp(+)[Ident(a) BinOp(*)[Ident(b) Ident(c)]]");
    CHECK(BodyShape("a*b@c") == "BinOp(*)[Ident(a) BinOp(@)[Ident(b) Ident(c)]]");
    CHECK(BodyShape("a@b*c") == "BinOp(*)[BinOp(@)[Ident(a) Ident(b)] Ident(c)]");
    CHECK(BodyShape("a.b(x)") == "Apply[Access(b)[Ident(a)] Ident(x)]");
    CHECK(BodyShape("a'.b") == "Access(b)[Delay1[Ident(a)]]");
    CHECK(BodyShape("a@b'") == "BinOp(@)[Ident(a) Delay1[Ident(b)]]");
}

TEST_CASE("level 2 admits `:` but not `,`") {
    CHECK(BodyShape("f(a : b, c)") == "Apply[Ident(f) Seq[Ident(a) Ident(b)] Ident(c)]");
    CHECK(BodyShape("f((a, b))") == "Apply[Ident(f) Par[Ident(a) Ident(b)]]");
    CHECK(!Accepts("process = f(a with { b = 1; });"));
}

TEST_CASE("prefix minus: the grammar's three productions, which desugar differently") {
    CHECK(BodyShape("-x") == "NegIdent(x)");
    CHECK(BodyShape("-3") == "Int(-3)");
    CHECK(BodyShape("-3.5") == "Real(-3.5)");
    CHECK(BodyShape("-(1+2)") == "Apply[Prim(-) BinOp(+)[Int(1) Int(2)]]");
    CHECK(BodyShape("+3") == "Int(+3)");
    CHECK(BodyShape("a-3") == "BinOp(-)[Ident(a) Int(3)]");
    CHECK(BodyShape("a- -3") == "BinOp(-)[Ident(a) Int(-3)]");
    CHECK(BodyShape("a : -") == "Seq[Ident(a) Prim(-)]");
    CHECK(BodyShape("-x'") == "Delay1[NegIdent(x)]");
}

TEST_CASE("different spellings of one meaning are different terms") {
    Terms t;
    for (const auto &[a, b] :
         {std::pair{"^", "pow"}, {"x :> y", "x +> y"}, {"3", "3."}, {"3", "3f"}, {".5", "0.5"}, {"3", "+3"}, {"route(2, 2)", "route(2, 2, 1, 1)"}}) {
        CAPTURE(a);
        const ParseResult first = Parse(t, std::format("process = {};", a)), second = Parse(t, std::format("process = {};", b));
        REQUIRE(first.Diags.empty());
        REQUIRE(second.Diags.empty());
        CHECK(first.Root != second.Root);
    }
    CHECK(BodyShape("x^y") == "BinOp(^)[Ident(x) Ident(y)]");
    CHECK(BodyShape("route(2, 2)") == "Route[Int(2) Int(2)]");
}

TEST_CASE("what the reference rejects") {
    CHECK_FALSE(Accepts("process = foo with { import(\"x.lib\"); foo = 1; };"));
    // Keyword-spelled foreign names.
    CHECK_FALSE(Accepts("process = ffunction(float sinf|sin|sinl(float), <math.h>, \"\");"));
}

TEST_CASE("an item that is missing a closing bracket, `;` or `,` keeps its tree, inside a Hole") {
    const auto shape = [](std::string_view src) {
        Terms t;
        const ParseResult r = Parse(t, src);
        CHECK_FALSE(r.Diags.empty());
        return Shape(t, r.Root);
    };
    CHECK(shape("process = f(a, b") == "Program[Hole[Definition(process)[Clause[Apply[Ident(f) Ident(a) Ident(b)]]]]]");
    CHECK(shape("process = \\(x).(x : (g") == "Program[Hole[Definition(process)[Clause[Lambda[Str(x) Seq[Ident(x) Ident(g)]]]]]]");
    CHECK(shape("process = par(i, 4 x);") == "Program[Hole[Definition(process)[Clause[Iterate[Int(4) Ident(x)]]]]]");
    // The items after it are read as they are written, and so is the item around it.
    CHECK(
        shape("f(x) = x : g(3, c\ng = 1;") ==
        "Program[Hole[Definition(f)[Clause[Ident(x) Seq[Ident(x) Apply[Ident(g) Int(3) Ident(c)]]]]] Definition(g)[Clause[Int(1)]]]"
    );
    CHECK(shape("process = a with { b = 1 };") == "Program[Definition(process)[Clause[With[Ident(a) Hole[Definition(b)[Clause[Int(1)]]]]]]]");
    // Every clause of a definition is in the Hole.
    CHECK(shape("f(0) = 1;\nf(n) = n") == "Program[Hole[Definition(f)[Clause[Int(0) Int(1)] Clause[Ident(n) Ident(n)]]]]");
    // The Hole holds the item and not its text, which can be the rest of the file.
    Terms t;
    const ParseResult r = Parse(t, "process = a with { b = 1;\nc = 2;\n");
    CHECK(Shape(t, r.Root) == "Program[Hole[Definition(process)[Clause[With[Ident(a) Definition(b)[Clause[Int(1)]] Definition(c)[Clause[Int(2)]]]]]]]");
    CHECK(t.Lexeme(t.Child(r.Root, 0)).empty());
    CHECK(PrintTerm(t, r.Root) == "process = a with {\n    b = 1;\n    c = 2;\n};");
}

TEST_CASE("a missing operand, member or first argument of a keyword is empty") {
    Terms t;
    const auto shape = [&](std::string_view src) { return Shape(t, Parse(t, src).Root); };
    CHECK(shape("process = a : ;") == "Program[Hole[Definition(process)[Clause[Seq[Ident(a) Hole]]]]]");
    CHECK(shape("process = f(a, ") == "Program[Hole[Definition(process)[Clause[Apply[Ident(f) Ident(a) Hole]]]]]");
    CHECK(shape("process = lib.;") == "Program[Hole[Definition(process)[Clause[Access()[Ident(lib)]]]]]");
    CHECK(shape("process = hslider(") == "Program[Hole[Definition(process)[Clause[NumericWidget[Hole Hole Hole Hole]]]]]");
    // The empty operand is after the text before it, and what holds it begins there.
    const ParseResult r = Parse(t, "x = : b;");
    RefId empty = NoRef;
    for (RefId i = 0; i < r.Refs.Refs.size(); ++i)
        if (t.KindOf(r.Refs.Refs[i].ValueId) == Kind::Hole) empty = i;
    CHECK(r.Refs.Refs[empty].SpanBegin == 3);
    CHECK(r.Refs.Refs[empty].SpanEnd == 3);
    CHECK(r.Refs.Refs[r.Refs.PathTo(empty).rbegin()[1]].SpanBegin == 3);
}

TEST_CASE("an unreadable item is a Hole over its text, with its parsed expressions") {
    Terms t;
    const std::string src = "lp(fc ?\n? bad;\ngood = 1;";
    const ParseResult r = Parse(t, src);
    CHECK(Shape(t, r.Root) == "Program[Hole[Ident(fc)] Definition(good)[Clause[Int(1)]]]");
    CHECK(t.Lexeme(t.Child(r.Root, 0)) == "lp(fc ?\n? bad;");
    // What follows the incomplete item is an item of its own.
    CHECK(Shape(t, Parse(t, "bad = ?;\ngood = 1;").Root) == "Program[Hole[Definition(bad)[Clause[Hole]]] Hole Definition(good)[Clause[Int(1)]]]");
}

TEST_CASE("a malformed item ends before the next definition, which begins with a word followed by `=`, or by parameters and `=`") {
    Terms t;
    const auto shape = [&](std::string_view src) { return Shape(t, Parse(t, src).Root); };
    const std::string next = " Definition(g)[Clause[Int(1)]]]", with_parameter = " Definition(g)[Clause[Ident(x) Int(1)]]]";
    // An operand, a member or a first argument of a keyword is missing there.
    CHECK(shape("f = a :\ng = 1;") == "Program[Hole[Definition(f)[Clause[Seq[Ident(a) Hole]]]]" + next);
    CHECK(shape("f = a.\ng = 1;") == "Program[Hole[Definition(f)[Clause[Access()[Ident(a)]]]]" + next);
    CHECK(shape("f = par(\ng = 1;") == "Program[Hole[Definition(f)[Clause[Iterate[Hole Hole]]]]" + next);
    CHECK(shape("f = h(a,\ng = 1;") == "Program[Hole[Definition(f)[Clause[Apply[Ident(h) Ident(a) Hole]]]]" + next);
    CHECK(shape("f = a :\ng(x) = 1;") == "Program[Hole[Definition(f)[Clause[Seq[Ident(a) Hole]]]]" + with_parameter);
    CHECK(shape("f = (a : (b,\ng((x, y), z) = 1;").ends_with(" Definition(g)[Clause[Par[Ident(x) Ident(y)] Ident(z) Int(1)]]]"));
    // An unreadable item ends there too, and so does a head with an unclosed parenthesis.
    CHECK(shape("fo\ng = 1;") == "Program[Hole" + next);
    CHECK(shape("f(x\ng = 1;") == "Program[Hole[Ident(x)]" + next);
    CHECK(shape("f = a ? b\ng(x) = 1;") == "Program[Hole[Definition(f)[Clause[Ident(a)]]] Hole" + with_parameter);
    CHECK(shape("t(x,\ng(x) = 1;") == "Program[Hole[Ident(x) Hole]" + with_parameter);
    CHECK(
        shape("t(x,\ng = 1;\nprocess = t(g);") ==
        "Program[Hole[Ident(x) Hole] Definition(g)[Clause[Int(1)]] Definition(process)[Clause[Apply[Ident(t) Ident(g)]]]]"
    );
    // In a list of definitions the item is one of those: a definition in a list inside the item is not later than it.
    CHECK(
        shape("f = a with { b =\n c(x) = 2; };") ==
        "Program[Definition(f)[Clause[With[Ident(a) Hole[Definition(b)[Clause[Hole]]] Definition(c)[Clause[Ident(x) Int(2)]]]]]]"
    );
    CHECK(
        shape("f = a with { b = 1; } :\ng(x) = 1;") ==
        "Program[Hole[Definition(f)[Clause[Seq[With[Ident(a) Definition(b)[Clause[Int(1)]]] Hole]]]]" + with_parameter
    );
    // A list that is left open holds the definitions that follow it.
    CHECK(
        shape("f = a with { b = 1;\ng = 1;") ==
        "Program[Hole[Definition(f)[Clause[With[Ident(a) Definition(b)[Clause[Int(1)]] Definition(g)[Clause[Int(1)]]]]]]]"
    );
    // The clauses of the item itself are not later definitions. A clause of the same word that the item took as an operand is one.
    CHECK(shape("f(0) = 1;\nf(n) = n :\ng = 1;") == "Program[Hole[Definition(f)[Clause[Int(0) Int(1)] Clause[Ident(n) Seq[Ident(n) Hole]]]]" + next);
    CHECK(shape("f(0) = 1 :\nf(n) = n;") == "Program[Hole[Definition(f)[Clause[Int(0) Seq[Int(1) Hole]]]] Definition(f)[Clause[Ident(n) Ident(n)]]]");
    // A brace that does not open a list of definitions holds none: a definition after it is a later one.
    CHECK(shape("f = waveform {1,\ng = 1;") == "Program[Hole[Int(1)]" + next);
    CHECK(shape("f = case { (x) => a :\ng = 1;") == "Program[Hole[Definition(f)[Clause[Case[Hole[Rule[Ident(x) Seq[Ident(a) Hole]]]]]]]" + next);
    // An import or a declaration begins a later item too: an unreadable item ends before it.
    CHECK(
        shape("f = a ? b\nimport(\"b.lib\");\n? c\ndeclare name \"c\";") ==
        "Program[Hole[Definition(f)[Clause[Ident(a)]]] Hole Import(\"b.lib\") Hole Declare[Str(\"c\")]]"
    );
    // The item is parsed again from its start: nothing of the first try is left.
    CHECK(Parse(t, "f = a :\ng(x) = 1;").Diags.size() == 1);
    // Nested malformed items each end before their own next definition.
    CHECK(
        shape("a = b with { c = d with { e = f :\n g(x) = 1; } :\n h(x) = 1; } :\ni(x) = 1;") ==
        "Program[Hole[Definition(a)[Clause[Seq[With[Ident(b) Hole[Definition(c)[Clause[Seq[With[Ident(d) Hole[Definition(e)[Clause[Seq[Ident(f) Hole]]]] "
        "Definition(g)[Clause[Ident(x) Int(1)]]] Hole]]]] Definition(h)[Clause[Ident(x) Int(1)]]] Hole]]]] Definition(i)[Clause[Ident(x) Int(1)]]]"
    );
}

TEST_CASE("nested malformed items are each parsed again once") {
    // Thirty lists of definitions, each in an item of the list around it, and each item ends before a later definition.
    std::string src;
    for (int i = 0; i < 30; ++i) src += std::format("a{} = b with {{ ", i);
    src += "z = y :\n";
    for (int i = 30; i-- > 0;) src += std::format("g{}(x) = 1; }} :\n", i);
    src += "last(x) = 1;\n";
    Terms t;
    const ParseResult r = Parse(t, src);
    CHECK(r.Diags.size() == 31);
    REQUIRE(t.Children(r.Root).size() == 2);
    CHECK(t.KindOf(t.Child(r.Root, 0)) == Kind::Hole);
    CHECK(Shape(t, t.Child(r.Root, 1)) == "Definition(last)[Clause[Ident(x) Int(1)]]");
}

TEST_CASE("consecutive clauses of one name form one Definition") {
    Terms t;
    const ParseResult r = Parse(t, "f(0) = 1;\nf(1) = 2;\nprocess = f;");
    REQUIRE(r.Diags.empty());
    const auto stmts = t.Children(r.Root);
    REQUIRE(stmts.size() == 2);
    CHECK(t.KindOf(stmts[0]) == Kind::Definition);
    CHECK(t.Children(stmts[0]).size() == 2);
    const ParseResult split = Parse(t, "f(0) = 1;\ng = 3;\nf(1) = 2;");
    CHECK(t.Children(split.Root).size() == 3);
}

TEST_CASE("`[` heads two productions, separated by position") {
    CHECK(BodyShape("a[b = 1;]").starts_with("ModifLocalDef"));
    CHECK(BodyShape("[\"a\" -> b]").starts_with("Modulation"));
}

TEST_CASE("grouping parentheses live on the ref, not the value") {
    Terms t;
    const ParseResult plain = Parse(t, "process = a : b;");
    const ParseResult paren = Parse(t, "process = (a : b);");
    REQUIRE(paren.Diags.empty());
    CHECK(plain.Root == paren.Root);
    bool found = false;
    for (const TermRef &r : paren.Refs.Refs) {
        if (r.OuterBegin != r.SpanBegin) {
            found = true;
            CHECK(r.OuterEnd > r.SpanEnd);
        }
    }
    CHECK(found);
}

TEST_CASE("spans nest and cover their children") {
    Terms t;
    const std::string src = "process = (a : b) , c;";
    const ParseResult r = Parse(t, src);
    REQUIRE(r.Diags.empty());
    for (RefId i = 0; i < r.Refs.Refs.size(); ++i) {
        const TermRef &p = r.Refs.Refs[i];
        CHECK(p.OuterBegin <= p.SpanBegin);
        CHECK(p.OuterEnd >= p.SpanEnd);
        for (const RefId c : r.Refs.Children(i)) {
            CHECK(r.Refs.Refs[c].OuterBegin >= p.SpanBegin);
            CHECK(r.Refs.Refs[c].OuterEnd <= p.SpanEnd);
        }
    }
}

TEST_CASE("a byte's refs start at the innermost") {
    Terms t;
    const std::string src = "process = a : bbb;";
    const ParseResult r = Parse(t, src);
    const auto innermost = [&](std::string_view needle) { return r.Refs.Refs[r.Refs.Chain(uint32_t(src.find(needle) + 1)).at(0)].ValueId; };
    CHECK(t.KindOf(innermost("bbb")) == Kind::Ident);
    CHECK(t.Lexeme(innermost("bbb")) == "bbb");
    CHECK(t.KindOf(innermost(" : ")) == Kind::Seq);
    CHECK(r.Refs.Chain(uint32_t(src.size())).empty());
}

TEST_CASE("nesting past the depth bound is a diagnostic, not a crash") {
    Terms t;
    const std::string deep = std::format("process = {}1{};", std::string(MaxTermDepth + 8, '('), std::string(MaxTermDepth + 8, ')'));
    const ParseResult r = Parse(t, deep);
    bool found = false;
    for (const Diagnostic &d : r.Diags) found |= d.Code == Code::SynDepthExceeded;
    CHECK(found);
    CHECK(r.Root != NoTerm);

    const uint32_t ok = MaxTermDepth - 8;
    const std::string shallow = std::format("process = {}1{};", std::string(ok, '('), std::string(ok, ')'));
    const ParseResult s = Parse(t, shallow);
    CHECK(s.Diags.empty());
    CHECK(PrintTerm(t, s.Root) == "process = 1;");
}

TEST_CASE("interning deduplicates globally") {
    Terms t;
    const ParseResult a = Parse(t, "process = os::osc(440) : _;");
    const ParseResult b = Parse(t, "process = os::osc(440) : _;");
    CHECK(a.Root == b.Root);
    const size_t before = t.Size();
    Parse(t, "process = os::osc(440) : _;");
    CHECK(t.Size() == before);
}
