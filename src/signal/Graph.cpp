#include "signal/Graph.h"

#include "signal/Simplify.h"

namespace faustlens {

Graph::Graph(Session &s, const std::string &path, bool add_normal_form, MathBindings math)
    : Eval(s, path, add_normal_form), Prop(Eval.Boxes, s.Terms, Sigs, math), Box(Eval.Process()), Arity(Eval.Boxes.ArityOf(Box)),
      Ok(!Eval.Boxes.IsError(Box) && Arity.Known) {
    if (!Ok) return;
    const auto reject = [this](Code code, std::string payload) {
        Prop.Diags.push_back({.Code = code, .Payload = std::move(payload)});
        Ok = false;
    };
    if (Arity.Outs == 0) {
        reject(Code::PropNoOutput, {});
        return;
    }
    Outs = Normalize(Sigs, Types, Prop.Run(Box, Arity.Ins), add_normal_form);
    if (!Prop.Diags.empty()) Ok = false;
    if (!Sigs.DivisionsByZero.empty()) reject(Code::PropDivisionByZero, std::string(DivisionName(Sigs, Sigs.DivisionsByZero.front())));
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

UiNode Graph::Ui() const { return BuildUiTree(Prop.Ui, RootLabel(Eval.Metadata), KeepCounts(Sigs, Lowered())); }

std::vector<Diagnostic> Graph::Diagnostics() const {
    std::vector<Diagnostic> all = Eval.Diagnostics();
    all.append_range(Prop.Diags);
    return all;
}

} // namespace faustlens
