#include "query/Definition.h"

#include "doctest.h"

#include <algorithm>
#include <format>
#include <map>
#include <string>
#include <vector>

using namespace faustlens;

namespace {

using Files = std::map<std::string, std::string>;
using List = std::vector<std::string>;

std::string Text(Place p) { return p.File->Text.substr(p.Source().SpanBegin, p.Source().SpanEnd - p.Source().SpanBegin); }

// The text of each undefined identifier in a file. With a program, what the importing files define counts.
List Undefined(Session &s, const std::string &path, const char *program = nullptr) {
    const ParsedFile &file = s.TermsOf(path);
    List out;
    for (const Span &at : UndefinedIn(s, file, program ? &s.TermsOf(program) : nullptr)) out.push_back(file.Text.substr(at.Begin, at.End - at.Begin));
    return out;
}
// Drop the keywords, which every place has.
List WithoutKeywords(List all) {
    std::erase_if(all, [](const std::string &name) {
        return std::ranges::contains(Keywords(), std::string_view(name).substr(0, name.find('(')), &Spelling::Text);
    });
    return all;
}

// Mark the expression to look up in /m.dsp with `#` on either side.
Place Marked(Session &s, Files files) {
    std::string &main = files.at("/m.dsp");
    const size_t begin = main.find('#'), end = main.find('#', begin + 1) - 1;
    std::erase(main, '#');
    for (const auto &[path, text] : files) s.SetBuffer(path, text);
    const ParsedFile &f = s.TermsOf("/m.dsp");
    CAPTURE(f.Text);
    REQUIRE(f.Ok());
    for (const RefId r : f.Refs.Chain(uint32_t(begin)))
        if (f.Refs.Refs[r].SpanBegin == begin && f.Refs.Refs[r].SpanEnd == end) return {&f, r};
    FAIL("no expression is marked in ", f.Text);
    return {};
}

std::string Defined(Files files) {
    Session s;
    const auto found = DefinitionOf(s, Marked(s, std::move(files)));
    if (!found) return std::string("no: ") + found.error();
    return found->File->Path == "/m.dsp" ? Text(*found) : found->File->Path + ": " + Text(*found);
}
std::string Defined(const std::string &main) { return Defined(Files{{"/m.dsp", main}}); }

std::string Made(const std::string &main) {
    Session s;
    const auto found = Inside(s, Marked(s, {{"/m.dsp", main}}));
    if (!found) return std::string("no: ") + found.error();
    std::string out;
    for (const Place p : *found) out += (out.empty() ? "" : " | ") + Text(p);
    return out;
}

constexpr const char *Unknown = "no: this is undefined", *Parameter = "no: this is a parameter, which each call supplies",
                     *Patterns = "no: this is defined by pattern clauses, not by one body";

} // namespace

TEST_CASE("a name stands for the nearest definition around it") {
    CHECK(Defined("g = 2; process = _ : *(#g#);") == "2");
    CHECK(Defined("process = #g#; g = 1 : 2;") == "1 : 2");
    CHECK(Defined("process = #-g#; g = 5;") == "5");
    CHECK(Defined("g = 2; process = #g# with { g = 3; };") == "3");
    CHECK(Defined("g = 2; process = h with { g = 3; h = #g#; };") == "3");
    CHECK(Defined("g = 2; process = (h with { g = 3; h = g; }), #g#;") == "2");
    CHECK(Defined("process = #nope#;") == Unknown);
    CHECK(Defined("g = 1; g = 2; process = #g#;") == "no: this is defined more than once");
    CHECK(Defined("process = #1#;") == "no: this names no definition");
}

TEST_CASE("bound names have no definition") {
    CHECK(Defined("x = 1; f(x) = #x#; process = f(2);") == Parameter);
    CHECK(Defined("x = 1; f(y) = #x#; process = f(2);") == "1");
    CHECK(Defined("x = 1; f(x) = y with { y = #x#; }; process = f(2);") == Parameter);
    CHECK(Defined("x = 1; f(x) = #x# with { x = 3; }; process = f(2);") == "3");
    CHECK(Defined("x = 1; process = \\(x).(#x#)(2);") == Parameter);
    CHECK(Defined("x = 1; process = 2 : case { (x) => #x#; };") == Parameter);
    CHECK(Defined("x = 1; process = 2 : case { ((x,y)) => #y#; (y) => x; };") == Parameter);
    CHECK(Defined("i = 1; process = par(i, 3, #i#);") == "no: this is an iteration index");
    CHECK(Defined("i = 1; process = par(i, #i#, i);") == "1");
}

TEST_CASE("a recursive signal stands for the expression that computes it") {
    CHECK(Defined("process = #x# letrec { 'x = x + 1; };") == "x + 1");
    CHECK(Defined("process = x letrec { 'x = #y#; 'y = x * 2; };") == "x * 2");
    CHECK(Defined("k = 1; process = x letrec { 'x = #k#; where k = 2; };") == "2");
    CHECK(Defined("k = 1; process = #k# letrec { 'x = k; where k = 2; };") == "1");
}

TEST_CASE("a call stands for the body of its function") {
    CHECK(Defined("f(x) = x : g; g = _; process = #f(1)#;") == "x : g");
    CHECK(Defined("f(x) = \\(y).(x + y); process = #f(1)(2)#;") == "x + y");
    CHECK(Defined("process = #\\(y).(1 + y)#;") == "1 + y");
    CHECK(Defined("process = #\\(y).(1 + y)(2)#;") == "1 + y");
    CHECK(Defined("f = _; process = #f[g = 1;]#;") == "_");
    CHECK(Defined("f(0) = 1; f(n) = n; process = #f(3)#;") == Patterns);
    CHECK(Defined("f(x, x) = 1; process = #f(1, 1)#;") == Patterns);
    // Clauses count wherever they are.
    CHECK(Defined("f(0) = 1; g = 2; f(n) = n; process = #f(3)#;") == Patterns);
}

TEST_CASE("definitions come from imports, libraries and components") {
    const std::string lib = "a = 1; b = a : _; import(\"/deep.lib\");", deep = "a = 7; c = a;";
    const auto in = [&](const std::string &main) {
        return Defined({{"/m.dsp", main}, {"/l.lib", lib}, {"/deep.lib", deep}, {"/p.dsp", "gain = 3; process = _ : *(gain);"}});
    };
    CHECK(in("import(\"/l.lib\"); process = #b#;") == "/l.lib: a : _");
    CHECK(in("import(\"/l.lib\"); process = #c#;") == "/deep.lib: a");
    CHECK(in("import(\"/l.lib\"); process = #a#;") == "/l.lib: 1");
    CHECK(in("import(\"/l.lib\"); a = 5; process = #a#;") == "5");
    CHECK(in("import(\"/l.lib\"); import(\"/deep.lib\"); process = #a#;") == "/deep.lib: 7");
    CHECK(in("import(\"/deep.lib\"); import(\"/l.lib\"); process = #a#;") == "/l.lib: 1");
    CHECK(in("l = library(\"/l.lib\"); process = #l.b#;") == "/l.lib: a : _");
    CHECK(in("l = library(\"/l.lib\"); process = #l.c#;") == "/deep.lib: a");
    CHECK(in("process = #library(\"/l.lib\").b#;") == "/l.lib: a : _");
    CHECK(in("l = library(\"/l.lib\"); m = l; process = #m.b#;") == "/l.lib: a : _");
    CHECK(in("l = library(\"/l.lib\"); process = #l.nope#;") == Unknown);
    CHECK(in("process = #component(\"/p.dsp\")#;") == "/p.dsp: _ : *(gain)");
    CHECK(in("process = #component(\"/p.dsp\").gain#;") == "/p.dsp: 3");
    CHECK(in("process = #component(\"/none.dsp\")#;") == "no: this file cannot be found");
    // An import cycle ends the search.
    CHECK(Defined({{"/m.dsp", "import(\"/n.dsp\"); process = #z#;"}, {"/n.dsp", "import(\"/m.dsp\"); z = 4;"}}) == "/n.dsp: 4");
    CHECK(Defined({{"/m.dsp", "import(\"/n.dsp\"); process = #q#;"}, {"/n.dsp", "import(\"/m.dsp\"); z = 4;"}}) == Unknown);
}

TEST_CASE("members come from the environment that their owner stands for") {
    CHECK(Defined("e = environment { a = 1; b = a; }; process = #e.b#;") == "a");
    CHECK(Defined("e = environment { a = 1; b = #a#; }; a = 2; process = e.b;") == "1");
    CHECK(Defined("o = 9; e = environment { a = 1; }; process = #e.o#;") == "9");
    CHECK(Defined("e = environment { f = environment { a = 1; }; }; process = #e.f.a#;") == "1");
    CHECK(Defined("e = f with { f = environment { a = 1; }; }; process = #e.a#;") == "1");
    CHECK(Defined("e = environment { a = 1; b = 2; }; process = #e[a = 3;].a#;") == "3");
    CHECK(Defined("e = environment { a = 1; b = 2; }; process = #e[a = 3;].b#;") == "2");
    CHECK(Defined("e(x) = environment { a = x + 1; }; process = #e(1).a#;") == "x + 1");
    CHECK(Defined("e(x) = environment { a = x + 1; }; process = #e.a#;") == "no: only evaluation can tell what this names");
    CHECK(Defined("e = environment { a = 1; }; f(x) = x; process = #f(e).a#;") == "no: only evaluation can tell what this names");
    CHECK(Defined("e(x, y) = environment { a = x + 1; }; process = #e(1).a#;") == "no: only evaluation can tell what this names");
    CHECK(Defined("e = e.a; process = #e.b#;") == "no: this is defined by itself");
}

TEST_CASE("a stage is made of its definition, or else of its operands") {
    CHECK(Made("g = 2; process = #*(g)#;") == "g");
    CHECK(Made("f(x) = x; process = #f(3)#;") == "x");
    CHECK(Made("process = #a + b * 2#;") == "a | b * 2");
    CHECK(Made("process = #a : b with { a = 1; b = 2; }#;") == "a : b");
    CHECK(Made("process = #x letrec { 'x = 1; }#;") == "x");
    CHECK(Made("process = #hgroup(\"g\", a : b)#;") == "a : b");
    CHECK(Made("process = #par(i, n, f(i))#;") == "n | f(i)");
    CHECK(Made("process = #[\"g\": *(2) -> r]#;") == "r");
    CHECK(Made("process = #a'#;") == "a");
    CHECK(Made("process = #hslider(\"g\", start, 0, 1, 0.1)#;") == "start | 0 | 1 | 0.1");
    CHECK(Made("process = #waveform{1, 2}#;") == "no: there is nothing inside this stage");
    CHECK(Made("process = #_#;") == "no: there is nothing inside this stage");
    CHECK(Made("process = #case { (x) => x; }#;") == Patterns);
    CHECK(Made("process = #environment { a = 1; }#;") == "no: an environment has no diagram of its own");
}

TEST_CASE("a file's process can be written in a file it imports") {
    Session s;
    s.SetBuffer("/m.dsp", "import(\"/n.dsp\");");
    s.SetBuffer("/n.dsp", "process = _ : _;");
    const auto body = DefinitionOf(s, "/m.dsp", "process");
    REQUIRE(body);
    CHECK(body->File->Path == "/n.dsp");
    CHECK(Text(*body) == "_ : _");
    CHECK_FALSE(DefinitionOf(s, "/none.dsp", "process"));
}

TEST_CASE("the names at a place are those in scope there, and after a qualifier the members of what the qualifier names") {
    const Files files{
        {"/m.dsp",
         "import(\"/l.lib\");\ndoubleprecision gain(x) = *(x);\nf(a, b) = par(i, 2, ((#a# : g) letrec { 'r = r; })) with { g = b; h(c) = c; };\nprocess = f(1, "
         "2);\n"
         "fx = library(\"/k.lib\");\nmine = fx;\nenv = environment { one = 1; two(x) = x; };\n"},
        {"/l.lib", "gain = 2;\nimported = _;\n"},
        {"/k.lib", "import(\"/l.lib\");\nsub = library(\"/l.lib\");\nlp(N, fc) = _;\nhp = _;\ninner = environment { deep = 1; };\nalso = inner;\n"},
    };
    const auto names = [&](std::string_view qualifier) {
        Session s;
        List all = NamesAt(s, Marked(s, files), qualifier);
        // Every place has the keywords, and those written as calls have their parameters.
        if (qualifier.empty()) CHECK(std::ranges::contains(all, "sin"));
        if (qualifier.empty()) CHECK(std::ranges::contains(all, "hslider(\"label\", init, min, max, step)"));
        return WithoutKeywords(std::move(all));
    };
    // The file's own `gain` is nearer than the one it imports, and the parameters of other functions are out of scope.
    CHECK(names("") == List{"a", "b", "env", "f(a, b)", "fx", "g", "gain(x)", "h(c)", "i", "imported", "mine", "process", "r"});
    CHECK(names("fx") == List{"also", "gain", "hp", "imported", "inner", "lp(N, fc)", "sub"});
    CHECK(names("mine") == names("fx"));
    // `inner` is only a member of the library, and `also` is defined as it.
    CHECK(names("fx.inner") == List{"deep"});
    CHECK(names("fx.also") == List{"deep"});
    CHECK(names("env") == List{"one", "two(x)"});
    CHECK(names("nothing").empty());
    CHECK(names("gain").empty());
    CHECK(names("fx.nothing").empty());

    // The members of each name in scope, without what its file imports and without the libraries that it names.
    Session s;
    const Place at = Marked(s, files);
    CHECK(
        MembersAt(s, at) ==
        List{"fx.also", "mine.also", "fx.hp", "mine.hp", "fx.inner", "mine.inner", "fx.lp(N, fc)", "mine.lp(N, fc)", "env.one", "env.two(x)"}
    );

    const auto undefined = [&](std::string_view text) {
        List out;
        for (const Span &span : UndefinedIn(s, at, text)) out.emplace_back(text.substr(span.Begin, span.End - span.Begin));
        return out;
    };
    CHECK(undefined("a : g : gain(i) : fx.hp : r : imported").empty());
    CHECK(undefined("nope : fx.nope : nofx.hp") == List{"nope", "fx.nope", "nofx"});
    // The text binds names of its own, and a pattern uses none.
    CHECK(undefined("\\(q).(q + z)") == List{"z"});
    CHECK(undefined("t : u with { t = a; v(w) = w; }") == List{"u"});
    CHECK(undefined("case { (k) => k + w; }") == List{"w"});
    CHECK(undefined("par(j, 2, j + i)").empty());
    CHECK(undefined("a : (").empty());
}

TEST_CASE("a name defined twice in a list has no members, and a library imported at two levels is listed once") {
    Session s;
    const Place at = Marked(
        s,
        {{"/m.dsp",
          "import(\"/l.lib\");\ntwice = environment { a = 1; };\nother = 1;\ntwice = environment { b = 2; };\n"
          "process = environment { import(\"/l.lib\"); x = #_#; }.x;\n"},
         {"/l.lib", "env = environment { one = 1; };\n"}}
    );
    CHECK(MembersAt(s, at) == List{"env.one"});
    CHECK(MembersAt(s, at, "o") == List{"env.one"});
    CHECK(MembersAt(s, at, "t").empty());
    CHECK(NamesAt(s, at, "twice").empty());
    CHECK(NamesAt(s, at, {}, "tw") == List{"twice"});
    CHECK(NamesAt(s, at, "env", "o") == List{"one"});
    CHECK(NamesAt(s, at, "env", "t").empty());
}

TEST_CASE("with a program given, an imported file has in scope what is defined around the statement that imports it") {
    Session s;
    s.Vfs.AllowDiskReads = false;
    s.SetBuffer("/m.dsp", "import(\"/l.lib\");\nimport(\"/k.lib\");\ngain = 0.5;\nalone = library(\"/alone.lib\");\nprocess = scaled;\n");
    s.SetBuffer("/l.lib", "scaled = _ * gain * other.depth * missing : fromk;\nother = environment { depth = gain; };\n");
    s.SetBuffer("/k.lib", "fromk = _;\n");
    s.SetBuffer("/alone.lib", "import(\"/part.lib\");\nf = g : gain;\nbase = 1;\n");
    s.SetBuffer("/part.lib", "g = base : gain;\n");
    const ParsedFile &program = s.TermsOf("/m.dsp"), &library = s.TermsOf("/l.lib");
    CHECK(Undefined(s, "/l.lib") == List{"gain", "missing", "fromk", "gain"});
    CHECK(Undefined(s, "/l.lib", "/m.dsp") == List{"missing"});
    CHECK(Undefined(s, "/m.dsp", "/m.dsp").empty());
    // A file that `library` loads does not see the program's definitions. What that file imports sees the file's own definitions.
    CHECK(Undefined(s, "/alone.lib", "/m.dsp") == List{"gain"});
    CHECK(Undefined(s, "/part.lib", "/m.dsp") == List{"gain"});
    CHECK(Undefined(s, "/part.lib") == List{"base", "gain"});
    // A file that the program does not import only sees its own definitions.
    CHECK(Undefined(s, "/l.lib", "/alone.lib") == List{"gain", "missing", "fromk", "gain"});

    // Every query takes the program.
    const Place use = AtCursor(library, uint32_t(library.Text.find("gain") + 4));
    CHECK_FALSE(DefinitionOf(s, use));
    const auto definition = DefinitionOf(s, use, &program);
    REQUIRE(definition);
    CHECK(definition->File->Path == "/m.dsp");
    CHECK(Text(*definition) == "0.5");
    CHECK(Inside(s, use, &program));
    CHECK(NamesAt(s, use, {}, "ga").empty());
    CHECK(NamesAt(s, use, {}, "ga", &program) == List{"gain"});
    CHECK(NamesAt(s, use, {}, "fr", &program) == List{"fromk"});
    CHECK(NamesAt(s, use, "alone", {}, &program) == List{"base", "f", "g"});
    CHECK(MembersAt(s, use, "f", &program) == List{"alone.f"});
    CHECK(MembersAt(s, use, "d", &program) == List{"other.depth"});
    CHECK(UndefinedIn(s, use, "gain : fromk : nope").size() == 3);
    CHECK(UndefinedIn(s, use, "gain : fromk : nope", &program).size() == 1);
}

TEST_CASE("the scope of an import is that of its statement, and files that import each other end a lookup") {
    Session s;
    s.Vfs.AllowDiskReads = false;
    s.SetBuffer("/m.dsp", "top = 2;\ne = environment { import(\"/p.lib\"); k = 1; };\nf(x) = environment { import(\"/q.lib\"); };\nprocess = e.v;\n");
    s.SetBuffer("/p.lib", "v = k + top + x;\n");
    s.SetBuffer("/q.lib", "w = x + k;\n");
    s.SetBuffer("/a.dsp", "import(\"/b.dsp\");\nx = y + nope;\n");
    s.SetBuffer("/b.dsp", "import(\"/a.dsp\");\ny = x + none;\n");
    CHECK(Undefined(s, "/p.lib", "/m.dsp") == List{"x"});
    CHECK(Undefined(s, "/q.lib", "/m.dsp") == List{"k"});
    CHECK(Undefined(s, "/a.dsp", "/a.dsp") == List{"nope"});
    CHECK(Undefined(s, "/b.dsp", "/a.dsp") == List{"none"});
    CHECK(Undefined(s, "/a.dsp", "/b.dsp") == List{"nope"});
    const ParsedFile &b = s.TermsOf("/b.dsp");
    CHECK(NamesAt(s, AtCursor(b, uint32_t(b.Text.find("none") + 4)), {}, {}, &s.TermsOf("/a.dsp")).size() > 2);
}

TEST_CASE("text written for a place does not see what the expression at that place defines") {
    Session s;
    const Place at = Marked(s, {{"/m.dsp", "process = _ : (#own with { own = _; }#);\n"}});
    CHECK_FALSE(std::ranges::contains(NamesAt(s, at), "own"));
    CHECK(UndefinedIn(s, at, "own").size() == 1);
    CHECK(UndefinedIn(s, at, "own with { own = _; }").empty());
}

namespace {

// A file of its own, with the cursor where its text has `|`.
struct Typing {
    Session S;
    uint32_t Cursor;
    const ParsedFile *File;

    explicit Typing(std::string text, Files others = {}) : Cursor(uint32_t(text.find('|'))) {
        text.erase(Cursor, 1);
        for (const auto &[path, other] : others) S.SetBuffer(path, other);
        S.SetBuffer("/m.dsp", text);
        File = &S.TermsOf("/m.dsp");
    }
    Place At() const { return AtCursor(*File, Cursor); }
    // What is in scope at the cursor, apart from the keywords.
    List Names(std::string_view qualifier = {}) { return WithoutKeywords(NamesAt(S, At(), qualifier)); }
    List Undefined() { return ::Undefined(S, "/m.dsp"); }
};

} // namespace

TEST_CASE("the expression at a cursor is the one that the token before it is part of, or the operand after that token") {
    const auto at = [](const char *text) {
        const Typing t{text};
        const Place p = t.At();
        if (!p) return std::string("none");
        return std::format("{} `{}`{}", KindName(t.S.Terms.KindOf(p.Term())), Text(p), UsesNames(t.S.Terms, p) ? "" : ", not looked up");
    };
    CHECK(at("process = a : lowp|;") == "Ident `lowp`");
    CHECK(at("process = a : lo|wp;") == "Ident `lowp`");
    CHECK(at("process = a : fi.low|;") == "Access `fi.low`");
    CHECK(at("process = a : |b;") == "Ident `b`");
    CHECK(at("process = f(|3);") == "Int `3`");
    CHECK(at("process = a : b; // note|\n") == "Clause `process = a : b;`");
    CHECK(at("|process = a;") == "none");
    // In an incomplete item.
    CHECK(at("process = a : fi.|") == "Access `fi.`");
    CHECK(at("process = f(3, |") == "Hole ``");
    CHECK(at("process = f(3,   cu|\ng = 1;") == "Ident `cu`");
    // A parameter binds its names, and a parsed part of an unreadable item can be a parameter.
    CHECK(at("f(x|) = x;") == "Ident `x`, not looked up");
    CHECK(at("process = case { (x|, y) => x; };") == "Ident `x`, not looked up");
    CHECK(at("lp(fc|") == "Ident `fc`, not looked up");
    CHECK(at("process = \\(x|).(x);") == "Str `x`, not looked up");
}

TEST_CASE("an incomplete item has in scope what is bound around the cursor, and its definition is in scope in the file") {
    CHECK(Typing{"g = 1;\nf(x) = x : g(3, c|\nh(a) = 2;\n"}.Names() == List{"f(x)", "g", "h(a)", "x"});
    CHECK(Typing{"process = a : b with { c = 1; d(e) = c + |"}.Names() == List{"c", "d(e)", "e", "process"});
    CHECK(Typing{"process = \\(x).(par(i, 4, i * |"}.Names() == List{"i", "process", "x"});
    CHECK(Typing{"process = a letrec { 'r = 1; 's = |"}.Names() == List{"process", "r", "s"});
    CHECK(Typing{"f = case { (x, 0) => x; (y, z) => y + |"}.Names() == List{"f", "y", "z"});
    const Files lib{{"/l.lib", "lp(N, fc) = _;\nhp = _;\n"}};
    CHECK(Typing{"fi = library(\"/l.lib\");\nprocess = _ : fi.|", lib}.Names("fi") == List{"hp", "lp(N, fc)"});
    CHECK(Typing{"import(\"/l.lib\")\nprocess = l|", lib}.Names() == List{"hp", "lp(N, fc)", "process"});
    // A missing part binds nothing and defines nothing: an iteration index, and the expression before `letrec`.
    CHECK(Typing{"process = par(, 4, |"}.Names() == List{"process"});
    CHECK(Typing{"x = (letrec { f(|"}.Names() == List{"x"});
    CHECK(Typing{"x = letrec { 'y = z; };|"}.Undefined() == List{"z"});
    // The members of an environment are those of what it imports too, whatever was searched before.
    const Files nested{{"/a.lib", "e = environment { import(\"/std.lib\"); own = 1; };\n"}, {"/std.lib", "foo = 1;\nbar(x) = x;\n"}};
    CHECK(Typing{"import(\"/a.lib\");\nimport(\"/std.lib\");\nprocess = e.|;", nested}.Names("e") == List{"bar(x)", "foo", "own"});

    // The definition is in scope, but cannot be drawn or opened.
    Typing t{"f = 1\nprocess = f|;"};
    const auto found = DefinitionOf(t.S, t.At());
    REQUIRE_FALSE(found);
    CHECK(std::string_view(found.error()) == "its definition does not parse");
    CHECK_FALSE(DefinitionOf(t.S, "/m.dsp", "f"));
    CHECK(DefinitionOf(t.S, "/m.dsp", "process"));
}

TEST_CASE("the undefined identifiers of a file are found") {
    CHECK(
        Typing{"import(\"/l.lib\");\nf(x) = x : g : lp(1) : \\(y).(y + z);\nunused = nope.member : f;|", {{"/l.lib", "lp(N) = _;\n"}}}.Undefined() ==
        List{"g", "z", "nope"}
    );
    // An incomplete item defines its identifier. The missing member is not defined.
    CHECK(Typing{"f(x) = x : g(c|\nprocess = f : h : lib.;"}.Undefined() == List{"g", "c", "h", "lib"});
    CHECK(Typing{"import(\"/l.lib\")\nprocess = lp(1) : hp|;", {{"/l.lib", "lp(N) = _;\n"}}}.Undefined() == List{"hp"});
    // The members of a name that is defined twice are unknown. A later import wins over an earlier one.
    CHECK(Typing{"f = environment { a = 1; };\ng = 1;\nf = environment { b = 2; };\nprocess = f.zz;|"}.Undefined().empty());
    const Files twice{{"/a.lib", "e = environment { x = 1; };\n"}, {"/b.lib", "e = environment { y = 1; };\n"}};
    CHECK(Typing{"import(\"/a.lib\");\nimport(\"/b.lib\");\nprocess = e.x, e.y;|", twice}.Undefined() == List{"e.x"});
    // An environment with no definitions defines nothing, and the one that is written after it defines its own.
    CHECK(Typing{"process = (a.q with { a = environment { }; }), environment { x = y; y = 1; };|"}.Undefined() == List{"a.q"});
    // The definitions of an unreadable item are unknown.
    CHECK(Typing{"f(x|\nprocess = f : h;"}.Undefined().empty());
    // An item with a missing operand ends before the next definition.
    CHECK(Typing{"f(x) = x : g(|\nprocess = f : h;"}.Undefined() == List{"g", "h"});
}

TEST_CASE("a name is not marked where a file has an unreadable item or an import is missing") {
    constexpr std::string_view why = "unknown, because a file has an unreadable item or an import is missing";
    // An imported file with an unreadable item, and a missing import.
    Typing unread{"import(\"/l.lib\");\nlocal = environment { a = 1; };\nprocess = bar : foo|, local.zz;", {{"/l.lib", "bar = _;\nfoo(x\n"}}};
    CHECK(unread.Undefined().empty());
    CHECK(std::string_view(DefinitionOf(unread.S, unread.At()).error()) == why);
    Typing missing{"import(\"/nothere.lib\");\nprocess = foo|;"};
    missing.S.Vfs.AllowDiskReads = false;
    CHECK(missing.Undefined().empty());
    CHECK(std::string_view(DefinitionOf(missing.S, missing.At()).error()) == why);
    CHECK(std::string_view(DefinitionOf(missing.S, "/nothere.lib", "foo").error()) == why);
    // A member lookup stays in the library: a member that the library does not define is marked, and one of a library with an unreadable item is not.
    const Files libraries{{"/ok.lib", "a = 1;\n"}, {"/bad.lib", "a = 1;\nb(x\n"}};
    CHECK(
        Typing{"import(\"/nothere.lib\");\nok = library(\"/ok.lib\");\nbad = library(\"/bad.lib\");\nprocess = ok.zz, bad.zz;|", libraries}.Undefined() ==
        List{"ok.zz"}
    );
    // Nothing is marked in a file with an unreadable item: not even a member of a readable library.
    CHECK(Typing{"ok = library(\"/ok.lib\");\nf(x|\nprocess = ok.zz;", libraries}.Undefined().empty());
    // A file imported by a program file with an unreadable item.
    Typing imported{"scaled = gain|;", {{"/top.dsp", "import(\"/m.dsp\");\ngain(x\n"}}};
    CHECK(imported.Undefined() == List{"gain"});
    CHECK(Undefined(imported.S, "/m.dsp", "/top.dsp").empty());
}
