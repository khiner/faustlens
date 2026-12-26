// Check circuit equivalence after lift, print, parse, and evaluation.
#include "eval/Lift.h"
#include "conformance/CircuitCompare.h"
#include "conformance/Sweep.h"
#include "syntax/Printer.h"

#include "doctest.h"

#include <filesystem>
#include <format>
#include <string>
#include <vector>

using namespace faustlens;
using namespace faustlens::test;

TEST_CASE("lifting requires every symbolic slot to have a visible binder") {
    Terms terms;
    Circuits circuits;
    const CircuitId ambient = circuits.NewSlot("x"), local = circuits.NewSlot("y");
    const CircuitId body = circuits.Make(CircuitKind::Par, {ambient, local});
    const CircuitId lambda = circuits.Make(CircuitKind::Symbolic, {local, body});
    const auto unbound = Lift(terms, circuits, ambient);
    CHECK_FALSE(unbound);
    CHECK(unbound.Declined != nullptr);
    CHECK(unbound.At == ambient);
    const std::vector<SlotName> names{{circuits.Get(ambient).Aux, terms.InternStr("fl_slot2")}};
    const auto lifted = Lift(terms, circuits, lambda, names);
    REQUIRE(lifted);
    CHECK(PrintTerm(terms, lifted.Term) == "\\(fl_slot2_1).(fl_slot2,fl_slot2_1)");
    const CircuitId escaped = circuits.Make(CircuitKind::Par, {lambda, body});
    CHECK_FALSE(Lift(terms, circuits, escaped, names));
}

TEST_CASE("lifting a circuit: print it, read it back, and it is the same circuit") {
    namespace fs = std::filesystem;
    const auto paths = DspPaths();
    REQUIRE(paths.size() == 101);
    for (const auto &path : paths) {
        INFO(path.string());
        Session session;
        session.AddSearchPath(path.parent_path());
        const Evaluation eval = Evaluate(session, fs::weakly_canonical(path).string());
        const CircuitId circuit = eval.Process;
        REQUIRE(circuit != NoCircuit);
        const auto lifted = Lift(session.Terms, eval.Circuits, circuit);
        REQUIRE_MESSAGE(lifted, lifted.Declined);
        const auto text = "process = " + PrintTerm(session.Terms, lifted.Term) + ";\n";
        session.SetBuffer("/lift_test.dsp", text);
        const Evaluation relifted = Evaluate(session, "/lift_test.dsp");
        const CircuitId again = relifted.Process;
        REQUIRE(again != NoCircuit);
        const auto same = Isomorphic(eval.Circuits, circuit, relifted.Circuits, again);
        CHECK_MESSAGE(same, (same ? "" : same.error()));
    }
}

TEST_CASE("the lift takes the desugared spelling everywhere, with iterations unrolled") {
    struct Case {
        const char *Source;
        const char *Lifted;
    };
    for (const Case c : {
             Case{"process = _ + _;", "process = _,_ : +;"},
             Case{"process = _';", "process = _ : mem;"},
             Case{"process = 0 - _;", "process = 0,_ : -;"},
             Case{"process = _ @ 3;", "process = _,3 : @;"},
             Case{"process = _ ^ 2;", "process = _,2 : pow;"},
             Case{"process = par(i, 3, _ * i);", "process = (_,0 : *),(_,1 : *),(_,2 : *);"},
         }) {
        CAPTURE(c.Source);
        Session s;
        const std::string path = "/desugar.dsp";
        s.SetBuffer(path, c.Source);
        const Evaluation eval = Evaluate(s, path);
        const CircuitId circuit = eval.Process;
        REQUIRE(circuit != NoCircuit);
        const Lifted out = Lift(s.Terms, eval.Circuits, circuit);
        REQUIRE(out.Term != NoTerm);
        CHECK(std::format("process = {};", PrintTerm(s.Terms, out.Term)) == c.Lifted);
    }
}
