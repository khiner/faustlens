#pragma once

#include "Flat.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <vector>

namespace faustlens {

constexpr uint32_t BitsOf(int32_t v) { return std::bit_cast<uint32_t>(v); }
constexpr int32_t IntOf(uint32_t bits) { return std::bit_cast<int32_t>(bits); }
constexpr uint64_t BitsOf(double v) { return std::bit_cast<uint64_t>(v); }
constexpr double RealOf(uint32_t lo, uint32_t hi) { return std::bit_cast<double>(lo | (uint64_t(hi) << 32)); }

// Convert as ARM64 does: NaN is zero, and values out of range saturate.
constexpr int32_t ToInt(double v) { return v != v ? 0 : int32_t(std::min(2147483647.0, std::max(v, -2147483648.0))); }

// One node of a term, function, circuit or signal. The enumerators of its kind say what each field holds.
// Numbers use Payload, plus Aux for a double's high word.
struct Node {
    uint8_t Kind = 0;
    uint8_t Form = 0;
    uint32_t Payload = 0;
    uint32_t Aux = 0;
    uint32_t Children = 0;
    uint32_t ChildCount = 0;
};

// Give equal nodes one id. Derived::Added fills the derived tables for each new node.
template<class Derived, class Kind, class Id> struct Arena {
    static constexpr Id NotFound = HashIndex::None;

    std::vector<Node> Nodes;
    std::vector<Id> ChildPool;
    HashIndex Index;

    Arena() { Nodes.reserve(4096); }

    Id Make(Kind k, uint8_t form, uint32_t payload, uint32_t aux, std::span<const Id> children) {
        const uint64_t hash = HashOf(k, form, payload, aux, children);
        const Id known = Index.Find(hash, [&](Id id) {
            const Node &n = Nodes[id];
            return n.Kind == uint8_t(k) && n.Form == form && n.Payload == payload && n.Aux == aux && std::ranges::equal(children, Children(id));
        });
        if (known != NotFound) return known;
        const auto id = Id(Nodes.size());
        Nodes.push_back({uint8_t(k), form, payload, aux, uint32_t(ChildPool.size()), uint32_t(children.size())});
        ChildPool.insert(ChildPool.end(), children.begin(), children.end());
        Index.Insert(hash, id);
        static_cast<Derived &>(*this).Added(id);
        return id;
    }
    Id Make(Kind k, uint8_t form, uint32_t payload, uint32_t aux, std::initializer_list<Id> children) {
        return Make(k, form, payload, aux, std::span<const Id>(children.begin(), children.size()));
    }
    Id Make(Kind k, std::span<const Id> children) { return Make(k, 0, 0, 0, children); }
    Id Make(Kind k, std::initializer_list<Id> children) { return Make(k, 0, 0, 0, children); }
    Id MakeLeaf(Kind k, uint32_t payload = 0, uint32_t aux = 0) { return Make(k, 0, payload, aux, std::span<const Id>{}); }
    Id Rebuild(Id id, std::span<const Id> children) {
        const Node n = Nodes[id]; // Copy before Make can reallocate.
        return Make(Kind(n.Kind), n.Form, n.Payload, n.Aux, children);
    }
    Id Rebuild(Id id, std::initializer_list<Id> children) { return Rebuild(id, std::span<const Id>(children.begin(), children.size())); }
    Id MakeInt(int32_t v) { return MakeLeaf(Kind::Int, BitsOf(v)); }
    Id MakeReal(double v) {
        const uint64_t bits = BitsOf(v);
        return MakeLeaf(Kind::Real, uint32_t(bits), uint32_t(bits >> 32));
    }

    const Node &Get(Id id) const { return Nodes[id]; }
    Kind KindOf(Id id) const { return Kind(Nodes[id].Kind); }
    std::span<const Id> Children(Id id) const {
        const Node &n = Nodes[id];
        return {ChildPool.data() + n.Children, n.ChildCount};
    }
    Id Child(Id id, uint32_t i) const { return Children(id)[i]; }
    size_t Size() const { return Nodes.size(); }

    int32_t IntValue(Id id) const { return IntOf(Nodes[id].Payload); }
    double RealValue(Id id) const { return RealOf(Nodes[id].Payload, Nodes[id].Aux); }

    // Hash a reference to self by a marker, so a recursive node's hash does not depend on its id.
    static uint64_t HashOf(Kind k, uint8_t form, uint32_t payload, uint32_t aux, std::span<const Id> children, Id self = NotFound) {
        uint64_t h = Mix(Mix(Mix(Mix(0x243f6a8885a308d3ull, uint64_t(k)), form), payload), aux);
        for (const Id c : children) h = Mix(h, c == self ? 0x5e1f5e1f5e1f5e1full : c);
        return h;
    }
};

} // namespace faustlens
