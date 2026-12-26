#include "eval/Env.h"

#include <algorithm>

namespace faustlens {
namespace {

constexpr uint64_t Seed = 0x2545F4914F6CDD1Dull;

constexpr uint64_t NameKey(EnvId e, StrId name) { return (uint64_t(e) << 32) | name; }

bool Same(const Binding &a, const Binding &b) { return a.Name == b.Name && a.Kind == b.Kind && a.Id == b.Id && a.Env == b.Env && a.Meta == b.Meta; }

} // namespace

Envs::Envs() { Nodes.push_back({}); }

EnvId Envs::Push(EnvId parent, std::span<const Binding> bindings, bool barrier, uint32_t resolution) {
    uint64_t h = Mix(Seed, Nodes[parent].Hash);
    h = Mix(h, barrier ? 1u : 0u);
    h = Mix(h, resolution);
    for (const Binding &b : bindings) {
        h = Mix(h, (uint64_t(b.Name) << 32) | uint32_t(b.Kind));
        h = Mix(h, (uint64_t(b.Id) << 32) | b.Env);
        h = Mix(h, b.Meta);
    }

    const EnvId known = Layers.Find(h, [&](EnvId id) {
        const Node &n = Nodes[id];
        return n.Parent == parent && n.Barrier == barrier && n.Resolution == resolution && std::ranges::equal(bindings, Bindings(id), Same);
    });
    if (known != HashIndex::None) return known;

    const auto first = uint32_t(Pool.size());
    Pool.insert(Pool.end(), bindings.begin(), bindings.end());
    const auto id = EnvId(Nodes.size());
    Nodes.push_back({parent, first, uint32_t(bindings.size()), resolution, barrier, h});
    // Later bindings override earlier ones, so they are found first.
    for (uint32_t i = uint32_t(bindings.size()); i-- > 0;) Names.Insert(NameKey(id, bindings[i].Name), first + i);
    Layers.Insert(h, id);
    return id;
}

EnvId Envs::PushValue(EnvId parent, StrId name, BindKind kind, uint32_t id, EnvId env) {
    const Binding b{name, kind, id, env};
    return Push(parent, {&b, 1});
}

const Binding *Envs::LookupLocal(EnvId e, StrId name) const {
    const Node &n = Nodes[e];
    if (n.Count == 0) return nullptr;
    const uint32_t at = Names.Find(NameKey(e, name), [&](uint32_t i) { return i - n.First < n.Count && Pool[i].Name == name; });
    return at == HashIndex::None ? nullptr : &Pool[at];
}

const Binding *Envs::Lookup(EnvId e, StrId name, bool stop_at_barrier) const {
    for (; e != NilEnv; e = Nodes[e].Parent) {
        if (stop_at_barrier && Nodes[e].Barrier) return nullptr;
        if (const Binding *b = LookupLocal(e, name)) return b;
    }
    return nullptr;
}

uint32_t Envs::ResolutionOf(EnvId e) const {
    for (; e != NilEnv; e = Nodes[e].Parent)
        if (Nodes[e].Resolution != NoResolution) return Nodes[e].Resolution;
    return NoResolution;
}

EnvId Envs::ReplaceDefs(EnvId layer, std::span<const Binding> replacements) {
    std::vector<Binding> merged(Bindings(layer).begin(), Bindings(layer).end());
    for (const Binding &r : replacements) {
        const auto it = std::ranges::find_if(merged, [&](const Binding &b) { return b.Name == r.Name; });
        if (it != merged.end()) *it = r;
        else merged.push_back(r);
    }
    return Push(Nodes[layer].Parent, merged, Nodes[layer].Barrier, Nodes[layer].Resolution);
}

} // namespace faustlens
