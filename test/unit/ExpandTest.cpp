#include "eval/Expand.h"
#include "conformance/CircuitCompare.h"
#include "doctest.h"
#include "query/Definition.h"
#include "syntax/Splice.h"

using namespace faustlens;

TEST_CASE("materialization preserves lexical scope and program semantics") {
    for (const auto &[source, needle] : std::vector<std::pair<std::string, std::string>>{
             {"a=1; b=a with {a=2;}; process=b,a;", "b,a"},
             {"a=1; process=a+0 with {a=2;};", "a+0"},
             {"process(x,y)=x+y;", "x+y"},
             {"f(x)=x*2; process=f(3);", "f(3)"},
             {"process=par(i,3,_*i);", "par("},
             {"process(fl_slot1)=fl_slot1,\\(y).(y+fl_slot1);", "\\(y)"},
             {"process=environment{import(\"/gain.lib\"); twice=gain*2;}.twice;", "gain*2"}
         }) {
        CAPTURE(source);
        Session session;
        session.SetBuffer("/gain.lib", "gain=3;");
        session.SetBuffer("/expand.dsp", source);
        const auto before{Evaluate(session, "/expand.dsp")};
        const auto &file{session.TermsOf("/expand.dsp")};
        const auto selected{file.Refs.Chain(uint32_t(source.find(needle))).at(0)};
        const auto edit{Expand(session, file.Path, selected)};
        REQUIRE_MESSAGE(edit, (edit.Declined ? edit.Declined : ""));
        const auto script{SpliceContext(session.Terms, file.Text, file.Refs, file.Tokens).Splice(edit)};
        session.SetBuffer(file.Path, ApplyScript(source, script));
        const auto after{Evaluate(session, file.Path)};
        REQUIRE(after.Process != NoCircuit);
        CHECK(test::Isomorphic(before.Circuits, before.Process, after.Circuits, after.Process).has_value());
    }
}

TEST_CASE("an expression is written in its lexical scope, whether or not the program uses it") {
    for (const auto &[source, needle, written] : std::vector<std::tuple<std::string, std::string, std::string>>{
             {"unused=2+3; process=_;", "+3", "unused=5; process=_;"},
             {"f(x)=x*2; process=_;", "*2", "f(x)=x,2 : *; process=_;"},
             {"gain=2; process=_*gain : foo; foo=_;", "*gain", "gain=2; process=(_,2 : *) : foo; foo=_;"},
             {"unused=1:2; process=_;", ":2", ""},
         }) {
        CAPTURE(source);
        Session session;
        session.SetBuffer("/expand.dsp", source);
        const auto &file{session.TermsOf("/expand.dsp")};
        const auto edit{Expand(session, file.Path, file.Refs.Chain(uint32_t(source.find(needle))).at(0))};
        CHECK(bool(edit) == !written.empty());
        CHECK(bool(edit) == (edit.Declined == nullptr));
        if (edit) CHECK(ApplyScript(source, SpliceContext(session.Terms, file.Text, file.Refs, file.Tokens).Splice(edit)) == written);
    }
}

TEST_CASE("materialization rejects unresolved expressions and preserves an evaluated expression") {
    Session session;
    for (const auto &[source, valid] : std::vector<std::pair<std::string, bool>>{{"process=_,2:*;", true}, {"process=_:undefined_name;", false}}) {
        session.SetBuffer("/expand.dsp", source);
        const auto &file{session.TermsOf("/expand.dsp")};
        const auto edit{Expand(session, file.Path, DefinitionOf(session, file.Path, "process").value().Ref)};
        CHECK(bool(edit) == valid);
        if (valid) CHECK(SpliceContext(session.Terms, file.Text, file.Refs, file.Tokens).Splice(edit).empty());
        else CHECK(edit.Declined != nullptr);
    }
}
