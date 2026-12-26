// One compile of a program, from parsed files to signals.
#pragma once

#include "eval/Eval.h"
#include "signal/Plan.h"

namespace faustlens {

// Every pool starts empty, so the graph depends only on the evaluator's Inputs and the arguments.
struct Graph {
    Graph(Session &, const std::string &path, bool add_normal_form = true, MathBindings = MathBindings::LateBound);

    Evaluator Eval;
    Signals Sigs;
    // Types of the signals that Outs and Lowered reach.
    mutable Types Types{Sigs};
    Propagator Prop;
    BoxId Box = NoBox;
    Arity Arity;
    std::vector<SigId> Outs;
    bool Ok = false;

    // Outs after constant propagation, which Lower and Ui read.
    const std::vector<SigId> &Lowered() const;
    // Lower nodes reachable from Lowered.
    std::expected<Plan, std::string> Lower() const;
    // Return widgets present after simplification and constant propagation, under the program's name.
    UiNode Ui() const;
    // Return syntax, evaluation, then propagation diagnostics.
    std::vector<Diagnostic> Diagnostics() const;

private:
    mutable std::vector<SigId> LoweredFrom, LoweredOuts;
    mutable FlatMap<SigId, SigId> LoweredMemo;
    mutable bool LoweredDividesByZero = false;
};

} // namespace faustlens
