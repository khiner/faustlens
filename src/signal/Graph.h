// One compile of a program, from parsed files to signals.
#pragma once

#include "eval/Evaluation.h"
#include "signal/Plan.h"
#include "signal/Propagate.h"

namespace faustlens {

// Every pool starts empty, so the graph depends only on the evaluation's Inputs and the arguments.
struct Graph {
    // Compile the root file's process, or the definition that `root` names.
    Graph(Session &, const std::string &path, bool add_normal_form = true, MathBindings = MathBindings::LateBound, std::string_view root = "process");

    Evaluation Evaluation;
    Signals Sigs;
    // Types of the signals that Outs and Lowered reach.
    mutable Types Types{Sigs};
    Propagator Prop;
    Arity Arity;
    std::vector<SigId> Outs;
    // Why the circuit has no signals.
    std::vector<Diagnostic> Rejected;
    bool Ok = false;

    // Outs after constant propagation, which Lower and Ui read.
    const std::vector<SigId> &Lowered() const;
    // Lower nodes reachable from Lowered.
    std::expected<Plan, std::string> Lower() const;
    // Return widgets present after simplification and constant propagation, under the program's name.
    UiNode Ui() const;
    // Return syntax, evaluation, then propagation diagnostics.
    std::vector<Diagnostic> Diagnostics(Session &) const;

private:
    mutable std::vector<SigId> LoweredFrom, LoweredOuts;
    mutable FlatMap<SigId, SigId> LoweredMemo;
    mutable bool LoweredDividesByZero = false;
};

} // namespace faustlens
