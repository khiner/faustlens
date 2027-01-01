#include "query/Origins.h"
#include "query/Source.h"
#include "signal/Graph.h"

#include "doctest.h"

#include <algorithm>
#include <string>
#include <vector>

using namespace faustlens;

namespace {

// Return each control with the text of an expression that declares it.
std::vector<std::string> Declared(const std::string &source) {
    Session s;
    s.SetBuffer("/p.dsp", source);
    const Graph graph(s, "/p.dsp");
    REQUIRE(graph.Ok);
    const ParsedFile &f = s.TermsOf("/p.dsp");
    std::vector<std::string> out;
    for (const ControlOrigin &o : ControlOrigins(s.Terms, graph))
        for (const Span &at : Marks(f, o.Term)) out.push_back(o.Label + " " + f.Text.substr(at.Begin, at.End - at.Begin));
    return out;
}

} // namespace

TEST_CASE("every control names the expressions that declare it") {
    using Lines = std::vector<std::string>;
    CHECK(Declared("process = _ * button(\"b\");") == Lines{"b button(\"b\")"});
    CHECK(Declared("process = par(i, 2, _ * checkbox(\"c%i\"));") == Lines{"c0 checkbox(\"c%i\")", "c1 checkbox(\"c%i\")"});
    CHECK(Declared("b = button(\"b\");\nprocess = hgroup(\"x\", b) + hgroup(\"y\", b);") == Lines{"b/x button(\"b\")", "b/y button(\"b\")"});
    // Equal expressions are one, whether or not the program reaches them.
    CHECK(Declared("unused = button(\"b\");\nprocess = _ * button(\"b\");") == Lines{"b button(\"b\")", "b button(\"b\")"});
    // A control removed by simplification is not listed.
    CHECK(Declared("process = _ * button(\"b\") + 0 * button(\"gone\");") == Lines{"b button(\"b\")"});
}
