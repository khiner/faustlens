#include "signal/Ui.h"

#include "eval/Evaluation.h"

#include <algorithm>
#include <format>
#include <span>

namespace faustlens {

namespace {

// The group of this name inside another, added if it is new.
UiNode &Descend(UiNode &group, const PathSeg &seg) {
    for (UiNode &c : group.Children)
        if (c.IsGroup && c.Raw == seg.Name) return c;
    return group.Children.emplace_back(UiNode{.IsGroup = true, .Orient = seg.Group, .Raw = seg.Name});
}

// Name the nodes and sort each group by raw label bytes, once every widget is in place.
void Finish(UiNode &n) {
    ExtractMetadata(n.Raw, n.Label, n.Meta);
    std::ranges::stable_sort(n.Children, {}, &UiNode::Raw);
    for (UiNode &c : n.Children) Finish(c);
}

// Assign bargraph counters after determining emission order.
void NameTheUnnamed(UiNode &n, int &h, int &v) {
    if (n.Label.empty()) {
        if (n.IsGroup) n.Label = "0x00";
        else if (n.Kind == UiKind::HBargraph) n.Label = std::format("hbargraph{}", h++);
        else if (n.Kind == UiKind::VBargraph) n.Label = std::format("vbargraph{}", v++);
        else n.Label = "0x00";
    }
    for (UiNode &c : n.Children) NameTheUnnamed(c, h, v);
}

} // namespace

std::map<uint32_t, int> KeepCounts(const Signals &sigs, std::span<const SigId> roots) {
    std::map<uint32_t, int> keep;
    Reachable(sigs, roots, [&](SigId id) {
        if (IsLabelled(sigs.KindOf(id))) ++keep[sigs.Get(id).Payload];
        return true;
    });
    return keep;
}

UiNode BuildUiTree(std::span<const UiItem> items, std::string_view root_name, const std::map<uint32_t, int> &keep) {
    UiNode root{.IsGroup = true};
    for (const UiItem &w : items) {
        const auto it = keep.find(w.Label);
        if (it == keep.end()) continue;
        UiNode *group = &root;
        for (const PathSeg &seg : std::span(w.Path).first(w.Path.size() - 1)) group = &Descend(*group, seg);
        // Count distinct widget nodes in the graph.
        const auto already = std::ranges::count_if(group->Children, [&](const UiNode &c) { return !c.IsGroup && c.WidgetLabel == w.Label; });
        const UiNode widget{.Kind = w.Kind, .Raw = w.Path.back().Name, .Init = w.Init, .Min = w.Min, .Max = w.Max, .Step = w.Step, .WidgetLabel = w.Label};
        if (it->second > already) group->Children.insert(group->Children.end(), size_t(it->second - already), widget);
    }

    // Use the sole enclosing group as root, otherwise use the program name.
    UiNode out = root.Children.size() == 1 && root.Children[0].IsGroup ? std::move(root.Children[0]) : std::move(root);
    Finish(out);
    if (out.Label.empty()) out.Label = std::string(root_name);
    int h = 0, v = 0;
    NameTheUnnamed(out, h, v);
    return out;
}

std::string RootLabel(const MetaSet &meta) {
    std::string root;
    for (const auto &[k, v] : meta.Entries)
        if (k == "name") root = StripQuotes(v);
    return root;
}

namespace {

// Build the host path from cleaned root, group, and widget labels.
void Walk(const UiNode &n, const std::string &prefix, std::map<std::string, std::pair<int, int>> &seen) {
    const std::string path = prefix + "/" + n.Label;
    if (n.IsGroup) {
        for (const UiNode &c : n.Children) Walk(c, path, seen);
        return;
    }
    // Soundfiles have no scalar control field.
    if (n.Kind == UiKind::Soundfile) return;
    const bool bargraph = n.Kind == UiKind::VBargraph || n.Kind == UiKind::HBargraph;
    auto &[inputs, bargraphs] = seen[path];
    (bargraph ? bargraphs : inputs) += 1;
}

} // namespace

std::vector<Diagnostic> CheckPaths(const UiNode &tree) {
    std::map<std::string, std::pair<int, int>> seen;
    for (const UiNode &c : tree.Children) Walk(c, "/" + tree.Label, seen);

    std::vector<Diagnostic> out;
    for (const auto &[path, counts] : seen) {
        const auto [inputs, bargraphs] = counts;
        Diagnostic d;
        // Report the path directly to identify one occurrence of a shared term.
        if (inputs > 1) {
            d.Severity = Severity::Error;
            d.Code = Code::PropDuplicatePath;
            d.Payload = std::format("control path '{}' is used by {} input controls", path, inputs);
        } else if (inputs == 1 && bargraphs > 0) {
            d.Severity = Severity::Error;
            d.Code = Code::PropDuplicatePath;
            d.Payload = "control path '" + path + "' is used by an input control and a bargraph";
        } else if (bargraphs > 1) {
            d.Severity = Severity::Warning;
            d.Code = Code::PropDuplicateBargraphPath;
            d.Payload = std::format("bargraph path '{}' is used by {} bargraphs", path, bargraphs);
        } else {
            continue;
        }
        out.push_back(std::move(d));
    }
    return out;
}

} // namespace faustlens
