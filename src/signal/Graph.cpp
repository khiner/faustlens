#include "signal/Graph.h"

#include "signal/Simplify.h"

namespace faustlens {

Graph::Graph(Session &s, const std::string &path, bool add_normal_form, MathBindings math, std::string_view root)
    : Evaluation(Evaluate(s, path, add_normal_form, root)), Prop(Evaluation.Circuits, Sigs, math) {
    if (Evaluation.Process == NoCircuit) return;
    Arity = Evaluation.Circuits.ArityOf(Evaluation.Process);
    if (Arity.Outs == 0) {
        Rejected.push_back({.Code = Code::PropNoOutput});
        return;
    }
    Outs = Normalize(Sigs, Types, Prop.Run(Evaluation.Process), add_normal_form);
    if (!Sigs.DivisionsByZero.empty())
        Rejected.push_back({.Code = Code::PropDivisionByZero, .Payload = std::string(DivisionName(Sigs, Sigs.DivisionsByZero.front()))});
    Ok = Rejected.empty();
}

const std::vector<SigId> &Graph::Lowered() const {
    if (LoweredFrom != Outs) {
        const size_t divisions = Sigs.DivisionsByZero.size();
        LoweredOuts = PropagateConstants(Prop.Sigs, Types, Outs, LoweredMemo);
        LoweredDividesByZero = Sigs.DivisionsByZero.size() > divisions;
        LoweredFrom = Outs;
    }
    return LoweredOuts;
}

std::expected<Plan, std::string> Graph::Lower() const {
    const std::vector<SigId> &roots = Lowered();
    if (LoweredDividesByZero) return std::unexpected("a divisor is zero after constant propagation");
    return faustlens::Lower(Sigs, Types, roots).transform([this](Plan plan) {
        plan.RequiredMath = Prop.RequiredMath;
        plan.Inputs = Arity.Ins;
        return plan;
    });
}

UiNode Graph::Ui() const { return BuildUiTree(Prop.Ui, RootLabel(Evaluation.Metadata), KeepCounts(Sigs, Lowered())); }

std::vector<Diagnostic> Graph::Diagnostics(Session &session) const {
    std::vector<Diagnostic> all = Evaluation.Diagnostics(session);
    all.append_range(Rejected);
    return all;
}

} // namespace faustlens
