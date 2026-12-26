#include "query/Origins.h"

#include "signal/Graph.h"

#include <algorithm>

namespace faustlens {

std::vector<ControlOrigin> ControlOrigins(const Graph &graph) {
    const auto kept = KeepCounts(graph.Sigs, graph.Lowered());
    std::vector<ControlOrigin> out;
    for (const UiItem &control : graph.Prop.Ui)
        if (kept.contains(control.Label)) out.push_back({std::string(graph.Sigs.Str(control.Label)), control.Origin});
    std::ranges::sort(out);
    out.erase(std::ranges::unique(out).begin(), out.end());
    return out;
}

} // namespace faustlens
