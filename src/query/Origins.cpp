#include "query/Origins.h"

#include "signal/Graph.h"
#include "syntax/Edit.h"

#include <algorithm>

namespace faustlens {

std::vector<ControlOrigin> ControlOrigins(const Terms &terms, const Graph &graph) {
    const auto kept = KeepCounts(graph.Sigs, graph.Lowered());
    // One widget in several groups is several controls.
    FlatMap<CircuitId, FlatSet<uint32_t>> labels;
    for (const UiItem &control : graph.Prop.Ui)
        if (kept.contains(control.Label)) labels[control.Circuit].Insert(control.Label);

    std::vector<ControlOrigin> out;
    for (const auto &[key, circuit] : graph.Evaluation.Results) {
        const auto term = ValueId(key >> 32);
        if (!IsLabelled(terms.KindOf(term))) continue;
        if (const auto *controls = labels.Find(circuit))
            for (const uint32_t label : *controls) out.push_back({std::string(graph.Sigs.Str(label)), term});
    }
    std::ranges::sort(out);
    out.erase(std::ranges::unique(out).begin(), out.end());
    return out;
}

} // namespace faustlens
