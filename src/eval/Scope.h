// Interned scopes: what each name stands for where an expression is evaluated. Equal scopes have one id.
#pragma once

#include "Flat.h"
#include "syntax/Term.h"

#include <cstdint>
#include <span>
#include <vector>

namespace faustlens {

using ScopeId = uint32_t;

inline constexpr ScopeId NoScope = 0;
inline constexpr uint32_t NoResolution = 0xFFFFFFFFu;

enum class BindKind : uint8_t {
    Definition, // evaluated in the scope that contains it
    Closure, // `e[defs]`'s replacements, evaluated in their own scope
    Value, // already evaluated: a parameter, a pattern variable or an iteration index
};

struct Binding {
    StrId Name = 0;
    BindKind Kind = BindKind::Definition;
    uint32_t Id = 0; // a ValueId, or the id of an evaluator's result for BindKind::Value
    ScopeId Scope = NoScope; // BindKind::Closure only
    // `declare name key "v"` pairs, published only if the definition is evaluated.
    uint32_t Meta = 0xFFFFFFFFu;

    bool operator==(const Binding &) const = default;
};

struct Scopes {
    struct Node {
        ScopeId Parent = NoScope;
        uint32_t First = 0, Count = 0;
        uint32_t Resolution = NoResolution;
        bool Barrier = false;
    };
    std::vector<Node> Nodes;
    std::vector<Binding> Pool;
    HashIndex Layers;
    // Find a binding in Pool by layer and name.
    HashIndex Names;

    Scopes();

    ScopeId Push(ScopeId parent, std::span<const Binding> bindings, bool barrier = false, uint32_t resolution = NoResolution);
    ScopeId PushValue(ScopeId parent, StrId name, uint32_t id);
    // Stop LookupMatched at this layer.
    ScopeId PushBarrier(ScopeId parent) { return Push(parent, {}, true); }

    ScopeId Parent(ScopeId e) const { return Nodes[e].Parent; }
    std::span<const Binding> Bindings(ScopeId e) const {
        const Node &n = Nodes[e];
        return {Pool.data() + n.First, n.Count};
    }

    const Binding *LookupLocal(ScopeId, StrId name) const;
    // Find a name bound by the pattern being matched, which a barrier surrounds.
    const Binding *LookupMatched(ScopeId, StrId name) const;

    // Nearest enclosing file for component and library resolution.
    uint32_t ResolutionOf(ScopeId) const;

    ScopeId ReplaceDefs(ScopeId layer, std::span<const Binding> replacements);
};

} // namespace faustlens
