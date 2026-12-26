#include "query/Definition.h"

#include "doctest.h"

#include <algorithm>
#include <map>
#include <string>

using namespace faustlens;

namespace {

using Files = std::map<std::string, std::string>;

std::string Text(Place p) { return p.File->Text.substr(p.Source().SpanBegin, p.Source().SpanEnd - p.Source().SpanBegin); }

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

constexpr const char *Unknown = "no: nothing defines this name", *Parameter = "no: this is a parameter, which each call supplies",
                     *Patterns = "no: this is defined by patterns, which have no single diagram";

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
