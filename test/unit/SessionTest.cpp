#include "files/Session.h"
#include "conformance/CircuitCompare.h"
#include "query/Source.h"
#include "signal/Graph.h"
#include "unit/TempDir.h"

#include "doctest.h"

#include <format>
#include <string>

using namespace faustlens;
using namespace faustlens::test;

namespace {

Session Workspace() {
    Session s;
    s.SetBuffer("/imported.lib", "gain = 2;\n");
    s.SetBuffer("/library.lib", "gain = 3;\n");
    s.SetBuffer("/component.dsp", "process = 5;\n");
    s.SetBuffer("/main.dsp", "import(\"/imported.lib\");\nprocess = gain, library(\"/library.lib\").gain, component(\"/component.dsp\");\n");
    return s;
}

bool Declares(const Graph &g, std::string_view key) {
    return std::ranges::contains(g.Evaluation.Metadata.Entries, key, [](const auto &e) -> std::string_view { return e.first; });
}

} // namespace

TEST_CASE("a definition other than process compiles by name") {
    Session s;
    s.SetBuffer("/lib.lib", "wide = _ <: _, _;\n");
    s.SetBuffer("/named.dsp", "import(\"/lib.lib\");\nprocess = 1;\neffect = _, _ : + : *(0.5);\n");
    const auto named = [&](const char *path, const char *name) { return Graph(s, path, true, MathBindings::LateBound, name); };
    CHECK(Graph(s, "/named.dsp").Arity.Ins == 0);
    const Graph effect = named("/named.dsp", "effect");
    CHECK(effect.Ok);
    CHECK(effect.Arity.Ins == 2);
    CHECK(effect.Arity.Outs == 1);
    // A name that an import defines, and a file without a process.
    CHECK(named("/named.dsp", "wide").Arity.Outs == 2);
    CHECK(named("/lib.lib", "wide").Ok);
    CHECK_FALSE(Graph(s, "/lib.lib").Ok);

    const Graph missing = named("/named.dsp", "other");
    CHECK_FALSE(missing.Ok);
    REQUIRE(missing.Evaluation.Diags.size() == 1);
    CHECK(missing.Evaluation.Diags[0].Code == Code::EvalUnboundName);
    // A component is still the process of its file.
    s.SetBuffer("/uses.dsp", "effect = component(\"/named.dsp\"), 2;\n");
    const Evaluation uses = Evaluate(s, "/uses.dsp", true, "effect");
    CHECK(PrintCircuit(uses.Circuits, uses.Process) == "Par[Int(1) Int(2)]");
}

TEST_CASE("an edit to any file a program reads changes the next compile") {
    Session s = Workspace();
    CHECK(ShapeOf(s, "/main.dsp") == "Par[Int(2) Par[Int(3) Int(5)]]");
    s.SetBuffer("/imported.lib", "gain = 20;\n");
    CHECK(ShapeOf(s, "/main.dsp") == "Par[Int(20) Par[Int(3) Int(5)]]");
    s.SetBuffer("/library.lib", "gain = 30;\n");
    CHECK(ShapeOf(s, "/main.dsp") == "Par[Int(20) Par[Int(30) Int(5)]]");
    s.SetBuffer("/component.dsp", "process = 50;\n");
    CHECK(ShapeOf(s, "/main.dsp") == "Par[Int(20) Par[Int(30) Int(50)]]");
}

TEST_CASE("inputs change with parsed values and not with layout or comments") {
    Session s = Workspace();
    const Graph g(s, "/main.dsp");
    CHECK(g.Evaluation.Inputs.Files.size() == 4);
    CHECK(s.Unchanged(g.Evaluation.Inputs));

    s.SetBuffer("/library.lib", "\n\ngain   =   3;   // a comment\n");
    s.SetBuffer("/unread.dsp", "process = 7;\n");
    CHECK(s.Unchanged(g.Evaluation.Inputs));

    for (const char *path : {"/main.dsp", "/imported.lib", "/library.lib", "/component.dsp"}) {
        CAPTURE(path);
        const std::string before = s.TermsOf(path).Text;
        s.SetBuffer(path, before + "added = 1;\n");
        CHECK_FALSE(s.Unchanged(g.Evaluation.Inputs));
        s.SetBuffer(path, before);
        CHECK(s.Unchanged(g.Evaluation.Inputs));
    }
}

TEST_CASE("inputs change when an import resolves to another file") {
    Session s;
    s.SetBuffer("/main.dsp", "import(\"/late.lib\");\nimport(\"stdfaust.lib\");\nprocess = later;\n");
    const Graph missing(s, "/main.dsp");
    CHECK_FALSE(missing.Ok);
    CHECK(Raised(missing.Diagnostics(s), Code::ResFileNotFound));

    s.SetBuffer("/late.lib", "later = 4;\n");
    CHECK_FALSE(s.Unchanged(missing.Evaluation.Inputs));
    const Graph found(s, "/main.dsp");
    CHECK(found.Ok);
    CHECK(found.Diagnostics(s).empty());

    // An unsaved buffer shadows the embedded library of the same name.
    s.SetBuffer("stdfaust.lib", "later = 5;\n");
    CHECK_FALSE(s.Unchanged(found.Evaluation.Inputs));
    CHECK(ShapeOf(s, "/main.dsp") == "Int(5)");
}

TEST_CASE("a definition wins over the imports beside it, at the top level and in an environment") {
    Session s;
    s.SetBuffer("/a.lib", "foo = 1;\n");
    s.SetBuffer("/b.lib", "foo = 2;\n");
    const std::string statements = "import(\"/a.lib\"); import(\"/b.lib\"); foo = 3; ";
    for (const std::string &src : {statements + "process = foo;", "process = environment { " + statements + "}.foo;"}) {
        CAPTURE(src);
        s.SetBuffer("/main.dsp", src);
        CHECK(ShapeOf(s, "/main.dsp") == "Int(3)");
        CHECK(Raised(Graph(s, "/main.dsp").Diagnostics(s), Code::EvalRedefinition));
    }
}

TEST_CASE("a missing file is read again on the next compile, and a cached one after a touch") {
    const TempDir dir("faustlens_session_test");
    const std::string path = (dir.Path / "main.dsp").string();

    Session s;
    const Graph missing(s, path);
    CHECK(Raised(missing.Diagnostics(s), Code::ResReadError));
    CHECK(s.Unchanged(missing.Evaluation.Inputs));
    dir.Write("main.dsp", "process = 1;");
    CHECK_FALSE(s.Unchanged(missing.Evaluation.Inputs));
    CHECK(ShapeOf(s, path) == "Int(1)");
    dir.Write("main.dsp", "process = 2;");
    s.Touch(path);
    CHECK(ShapeOf(s, path) == "Int(2)");
}

TEST_CASE("every compile reports the errors and metadata of the files it reads, and no others") {
    Session s;
    s.SetBuffer("/a.lib", "declare author \"me\";\nsingleprecision a = 1;\na = 2;\n");
    s.SetBuffer("/b.lib", "declare version \"1\";\nb = 1 : (_,_);\n");
    s.SetBuffer("/main.dsp", "process = library(\"/a.lib\").a, library(\"/b.lib\").b;\n");
    for (int repeat = 0; repeat < 2; ++repeat) {
        const Graph g(s, "/main.dsp");
        CHECK_FALSE(g.Ok);
        CHECK(Raised(g.Diagnostics(s), Code::InfoPrecisionFiltered));
        CHECK(Raised(g.Diagnostics(s), Code::EvalArityMismatch));
        CHECK(Declares(g, "a.lib/author"));
        CHECK(Declares(g, "b.lib/version"));
    }
    s.SetBuffer("/main.dsp", "process = library(\"/a.lib\").a;\n");
    const Graph g(s, "/main.dsp");
    CHECK(g.Ok);
    CHECK(FirstError(g.Diagnostics(s)).empty());
    CHECK(Declares(g, "a.lib/author"));
    CHECK_FALSE(Declares(g, "b.lib/version"));
}

TEST_CASE("syntax errors name their file and move with its text while the program is reused") {
    Session s;
    s.SetBuffer("/lib.lib", "a = 1;\nb = );\n");
    s.SetBuffer("/main.dsp", "import(\"/lib.lib\");\nprocess = a;\n");
    const Graph g(s, "/main.dsp");
    const auto error = [&] {
        const auto diags = g.Diagnostics(s);
        REQUIRE_FALSE(diags.empty());
        return diags.front();
    };
    const Diagnostic before = error();
    CHECK(s.Terms.Str(before.File) == "/lib.lib");

    const std::string comment = "// moved\n";
    s.SetBuffer("/lib.lib", comment + s.TermsOf("/lib.lib").Text);
    REQUIRE(s.Unchanged(g.Evaluation.Inputs));
    const Diagnostic after = error();
    CHECK(after.Code == before.Code);
    CHECK(after.Begin == before.Begin + comment.size());
    CHECK(after.End == before.End + comment.size());
}

TEST_CASE("an import cycle is an error from either entry") {
    for (const auto &[file, name] : {std::pair{"/a.lib", "a"}, std::pair{"/b.lib", "b"}}) {
        CAPTURE(file);
        Session s;
        s.SetBuffer("/a.lib", "import(\"/b.lib\");\na = 1;\n");
        s.SetBuffer("/b.lib", "import(\"/a.lib\");\nb = 2;\n");
        s.SetBuffer("/main.dsp", std::format("import(\"{}\");\nprocess = {};\n", file, name));
        CHECK(Raised(Graph(s, "/main.dsp").Diagnostics(s), Code::ResImportCycle));
    }
}

TEST_CASE("a parsed file carries the refs and tokens of its current text") {
    Session s = Workspace();
    const ParsedFile &t = s.TermsOf("/main.dsp");
    REQUIRE(!t.Refs.Refs.empty());
    CHECK(!t.Tokens.empty());
    CHECK(t.Refs.Refs[t.Refs.Root()].ValueId == t.Root);
    const ValueId root = t.Root;
    const auto import = [&] { return t.Refs.Refs[t.Refs.Children(t.Refs.Root()).front()].SpanBegin; };
    CHECK(import() == 0);
    s.SetBuffer("/main.dsp", " " + t.Text);
    s.TermsOf("/main.dsp");
    CHECK(t.Root == root);
    CHECK(import() == 1);
}
