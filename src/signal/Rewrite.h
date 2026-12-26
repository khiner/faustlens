// Apply each rewrite once per original node in a bottom-up rebuild.
#pragma once

#include "signal/Signal.h"

#include <span>
#include <utility>
#include <vector>

namespace faustlens {

// Rebuilt children of the nodes in progress, on one stack instead of an allocation per node.
struct ChildStack {
    std::vector<SigId> Ids;

    // Rebuild each child of id with go, then return use(rebuilt children).
    template<class Go, class Use> SigId With(const Signals &s, SigId id, Go go, Use use) {
        const size_t base = Ids.size();
        // Read each child again because go can grow the arena.
        for (uint32_t i = 0; i < s.Get(id).ChildCount; ++i) {
            const SigId child = go(s.Child(id, i));
            Ids.push_back(child);
        }
        const SigId result = use(std::span<const SigId>(Ids).subspan(base));
        Ids.resize(base);
        return result;
    }
};

// Node receives the original id and rebuilt child ids; arena growth invalidates node references.
template<class Node> struct Rewriter {
    Signals &S;
    Node Rebuild;
    FlatMap<SigId, SigId> Done;
    ChildStack Kids;

    Rewriter(Signals &sigs, Node n) : S(sigs), Rebuild(std::move(n)) {}

    SigId Go(SigId id) {
        if (const SigId *done = Done.Find(id)) return *done;
        const bool rec = S.KindOf(id) == SigKind::Rec;
        const SigId open = rec ? S.OpenRec() : NoSig;
        if (rec) Done[id] = open;
        const SigId r =
            Kids.With(S, id, [&](SigId c) { return Go(c); }, [&](std::span<const SigId> kids) { return rec ? S.CloseRec(open, kids) : Rebuild(id, kids); });
        return Done[id] = r;
    }
};

// Share the memo across roots.
template<class Node> std::vector<SigId> Rewrite(Signals &s, std::span<const SigId> roots, Node node) {
    Rewriter<Node> r(s, std::move(node));
    std::vector<SigId> out;
    out.reserve(roots.size());
    for (const SigId x : roots) out.push_back(r.Go(x));
    return out;
}

} // namespace faustlens
