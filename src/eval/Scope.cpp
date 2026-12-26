#include "eval/Scope.h"

#include <algorithm>

namespace faustlens {
namespace {

constexpr uint64_t NameKey(ScopeId e, StrId name) { return (uint64_t(e) << 32) | name; }

} // namespace

Scopes::Scopes() { Nodes.push_back({}); }

ScopeId Scopes::Push(ScopeId parent, std::span<const Binding> bindings, bool barrier, uint32_t resolution) {
    uint64_t h = Mix(Mix(parent, barrier), resolution);
    for (const Binding &b : bindings) {
        h = Mix(h, (uint64_t(b.Name) << 32) | uint32_t(b.Kind));
        h = Mix(h, (uint64_t(b.Id) << 32) | b.Scope);
        h = Mix(h, b.Meta);
    }

    const ScopeId known = Layers.Find(h, [&](ScopeId id) {
        const Node &n = Nodes[id];
        return n.Parent == parent && n.Barrier == barrier && n.Resolution == resolution && std::ranges::equal(bindings, Bindings(id));
    });
    if (known != HashIndex::None) return known;

    const auto first = uint32_t(Pool.size());
    Pool.insert(Pool.end(), bindings.begin(), bindings.end());
    const auto id = ScopeId(Nodes.size());
    Nodes.push_back({parent, first, uint32_t(bindings.size()), resolution, barrier});
    // Later bindings override earlier ones, so they are found first.
    for (uint32_t i = uint32_t(bindings.size()); i-- > 0;) Names.Insert(NameKey(id, bindings[i].Name), first + i);
    Layers.Insert(h, id);
    return id;
}

ScopeId Scopes::PushValue(ScopeId parent, StrId name, uint32_t id) {
    const Binding b{name, BindKind::Value, id};
    return Push(parent, {&b, 1});
}

const Binding *Scopes::LookupLocal(ScopeId e, StrId name) const {
    const Node &n = Nodes[e];
    if (n.Count == 0) return nullptr;
    const uint32_t at = Names.Find(NameKey(e, name), [&](uint32_t i) { return i - n.First < n.Count && Pool[i].Name == name; });
    return at == HashIndex::None ? nullptr : &Pool[at];
}

const Binding *Scopes::LookupMatched(ScopeId e, StrId name) const {
    for (; e != NoScope && !Nodes[e].Barrier; e = Nodes[e].Parent)
        if (const Binding *b = LookupLocal(e, name)) return b;
    return nullptr;
}

uint32_t Scopes::ResolutionOf(ScopeId e) const {
    for (; e != NoScope; e = Nodes[e].Parent)
        if (Nodes[e].Resolution != NoResolution) return Nodes[e].Resolution;
    return NoResolution;
}

ScopeId Scopes::ReplaceDefs(ScopeId layer, std::span<const Binding> replacements) {
    std::vector<Binding> merged(Bindings(layer).begin(), Bindings(layer).end());
    for (const Binding &r : replacements) {
        const auto it = std::ranges::find_if(merged, [&](const Binding &b) { return b.Name == r.Name; });
        if (it != merged.end()) *it = r;
        else merged.push_back(r);
    }
    return Push(Nodes[layer].Parent, merged, Nodes[layer].Barrier, Nodes[layer].Resolution);
}

} // namespace faustlens
