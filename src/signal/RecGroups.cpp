#include "signal/RecGroups.h"

#include "signal/Components.h"
#include "signal/ContentHash.h"
#include "signal/Rewrite.h"
#include "signal/Simplify.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace faustlens {
namespace {

bool IsProj(const Signals &s, SigId id) { return s.KindOf(id) == SigKind::Proj; }

// A member defined as y@n with literal n, or as another projection, needs no storage.
// Each read of it is replaced by a read of y delayed n samples further.
struct AliasDissolver {
    struct Alias {
        SigId Payload;
        int32_t Amount;
    };

    Signals &S;
    FlatMap<SigId, Alias> Aliases;
    std::vector<SigId> Done; // by original id, or NoSig
    ChildStack Kids;

    AliasDissolver(Signals &s, std::span<const SigId> roots) : S(s), Done(s.Size(), NoSig) {
        FlatMap<SigId, Alias> raw;
        Reachable(S, roots, [&](SigId id) {
            if (!IsProj(S, id)) return true;
            const SigId group = S.Child(id, 0);
            if (S.Get(id).Payload >= S.Get(group).ChildCount) return true;
            const SigId def = S.DefinitionOf(id);
            if (IsProj(S, def)) {
                raw.Insert(id, def, 0);
            } else if (S.KindOf(def) == SigKind::Delay && S.IsInt(S.Child(def, 1))) {
                const int32_t amount = S.IntValue(S.Child(def, 1));
                if (amount >= 1) raw.Insert(id, S.Child(def, 0), amount);
                else if (amount == 0 && IsProj(S, S.Child(def, 0))) raw.Insert(id, S.Child(def, 0), 0);
            }
            return true;
        });

        // An alias whose payload contains the alias, directly or through other aliases, is a delay loop and is not replaced.
        FlatMap<SigId, std::vector<SigId>> mentions;
        IdSet seen(S.Size());
        for (const auto &[alias, a] : raw) {
            seen.Clear();
            std::vector<SigId> work{a.Payload};
            Walk(S, work, [&](SigId n) {
                if (!seen.Insert(n)) return false;
                if (raw.contains(n)) mentions[alias].push_back(n);
                return !IsProj(S, n);
            });
        }
        for (const auto &[alias, a] : raw) {
            seen.Clear();
            std::vector<SigId> work = mentions[alias];
            bool cyclic = false;
            while (!work.empty() && !cyclic) {
                const SigId n = work.back();
                work.pop_back();
                cyclic = n == alias;
                if (cyclic || !seen.Insert(n)) continue;
                if (const auto *more = mentions.Find(n)) work.insert(work.end(), more->begin(), more->end());
            }
            if (!cyclic) Aliases.Insert(alias, a);
        }
    }

    SigId Delayed(SigId payload, SigId amount) { return S.Make(SigKind::Delay, {Go(payload), amount}); }

    SigId Go(SigId id) {
        if (Done[id] != NoSig) return Done[id];
        const auto go = [&](SigId c) { return Go(c); };

        if (S.KindOf(id) == SigKind::Rec) {
            const SigId g = S.OpenRec();
            Done[id] = g;
            const SigId closed = Kids.With(S, id, go, [&](std::span<const SigId> branches) { return S.CloseRec(g, branches); });
            return Done[id] = closed;
        }

        SigId r;
        if (const Alias *a = Aliases.Find(id)) {
            r = a->Amount == 0 ? Go(a->Payload) : Delayed(a->Payload, S.MakeInt(a->Amount));
        } else if (const Alias *d = S.KindOf(id) == SigKind::Delay ? Aliases.Find(S.Child(id, 0)) : nullptr) {
            // A delay of an alias becomes one delay of the payload by the sum of both amounts.
            r = Delayed(d->Payload, SimpBinOp(S, BinOpCode::Add, S.MakeInt(d->Amount), Go(S.Child(id, 1))));
        } else {
            r = Kids.With(S, id, go, [&](std::span<const SigId> kids) { return S.Rebuild(id, kids); });
        }
        return Done[id] = r;
    }
};

// The recursion graph has one node per projection and an edge to each projection its definition contains.
struct Partitioner {
    static constexpr uint32_t None = Components::None;

    Signals &S;
    std::vector<SigId> Projs; // live projections in discovery order
    std::vector<uint32_t> ProjAt; // index into Projs by id, or None
    // The projections that each projection's definition reads, as indices into Projs.
    std::vector<std::vector<uint32_t>> Reads;
    // Reads through no delayed operand determine the member order inside a group.
    std::vector<std::vector<uint32_t>> Instant;
    std::vector<uint32_t> ComponentOf; // by index into Projs
    std::vector<std::vector<SigId>> Members; // by component
    std::vector<uint8_t> Built;
    std::vector<SigId> Done; // by original id, or NoSig
    ChildStack Kids;
    // Non-projection ids in the order they were built, to clear those built for a discarded duplicate group.
    std::vector<SigId> Log;
    ContentHasher Content{S};
    FlatMap<uint64_t, SigId> Canonical; // by content
    IdSet Seen;

    explicit Partitioner(Signals &s) : S(s), ProjAt(s.Size(), None), Done(s.Size(), NoSig), Seen(s.Size() * 2) {}

    // Only the operand a delay shifts is read from an earlier sample.
    bool Delayed(SigId t, uint32_t k) const {
        switch (S.KindOf(t)) {
            case SigKind::Delay: return k == 0 && S.IsInt(S.Child(t, 1)) && S.IntValue(S.Child(t, 1)) >= 1;
            case SigKind::Delay1: return k == 0;
            case SigKind::Prefix: return k == 1;
            default: return false;
        }
    }

    // Record the projections that start reads, for projection from or for the outputs.
    void Discover(SigId start, uint32_t from) {
        Seen.Clear();
        std::vector<std::pair<SigId, bool>> stack{{start, false}};
        while (!stack.empty()) {
            const auto [t, delayed] = stack.back();
            stack.pop_back();
            // A shared projection can be read both ways, so each node is visited once per context.
            if (!Seen.Insert(size_t(t) * 2 + delayed)) continue;
            if (IsProj(S, t)) {
                if (ProjAt[t] == None) {
                    ProjAt[t] = uint32_t(Projs.size());
                    Projs.push_back(t);
                    Reads.emplace_back();
                    Instant.emplace_back();
                }
                if (from != None) {
                    Reads[from].push_back(ProjAt[t]);
                    if (!delayed) Instant[from].push_back(ProjAt[t]);
                }
                continue;
            }
            const auto kids = S.Children(t);
            for (uint32_t k = 0; k < kids.size(); ++k) stack.emplace_back(kids[k], Delayed(t, k));
        }
    }

    void Partition() {
        Components components(Reads);
        for (std::vector<uint32_t> &members : components.Members) Members.push_back(Ordered(std::move(members)));
        ComponentOf = std::move(components.Of);
        Built.assign(Members.size(), 0);
    }

    // Order members by definition creation, then place a member after the members it reads at the current sample.
    std::vector<SigId> Ordered(std::vector<uint32_t> members) const {
        std::ranges::sort(members, {}, [&](uint32_t m) { return S.DefinitionOf(Projs[m]); });
        std::vector<SigId> ordered;
        const FlatSet<uint32_t> inside(members.begin(), members.end());
        FlatSet<uint32_t> placed;
        for (bool progress = true; ordered.size() < members.size() && progress;) {
            progress = false;
            for (const uint32_t m : members) {
                if (placed.contains(m)) continue;
                const auto ready = [&](uint32_t q) { return q == m || !inside.contains(q) || placed.contains(q); };
                if (!std::ranges::all_of(Instant[m], ready)) continue;
                placed.Insert(m);
                ordered.push_back(Projs[m]);
                progress = true;
            }
        }
        if (ordered.size() < members.size()) {
            ordered.clear();
            for (const uint32_t m : members) ordered.push_back(Projs[m]);
        }
        return ordered;
    }

    void BuildComponent(uint32_t c) {
        const std::vector<SigId> &members = Members[c];
        const uint32_t first = ProjAt[members[0]];
        if (members.size() == 1 && !std::ranges::contains(Reads[first], first)) {
            Done[members[0]] = Build(S.DefinitionOf(members[0]));
            return;
        }
        // Register the projections before the definitions so internal references resolve.
        const size_t mark = Log.size();
        const SigId open = S.OpenRec();
        for (uint32_t j = 0; j < members.size(); ++j) Done[members[j]] = S.MakeProj(open, j);
        std::vector<SigId> defs;
        defs.reserve(members.size());
        for (const SigId m : members) defs.push_back(Build(S.DefinitionOf(m)));
        // Groups that are structurally equal after partitioning are one node.
        const SigId closed = S.CloseRec(open, defs);
        const SigId group = *Canonical.Insert(Content(closed), closed).first;
        if (group == open) return;
        for (size_t i = mark; i < Log.size(); ++i) Done[Log[i]] = NoSig;
        Log.resize(mark);
        for (uint32_t j = 0; j < members.size(); ++j) Done[members[j]] = S.MakeProj(group, j);
    }

    SigId Build(SigId t) {
        if (Done[t] != NoSig) return Done[t];
        if (IsProj(S, t)) {
            const uint32_t c = ComponentOf[ProjAt[t]];
            if (!Built[c]) {
                Built[c] = 1;
                BuildComponent(c);
            }
            return Done[t];
        }
        const SigId r = Kids.With(
            S, t, [&](SigId c) { return Build(c); },
            [&](std::span<const SigId> kids) { return std::ranges::equal(kids, S.Children(t)) ? t : S.Rebuild(t, kids); }
        );
        Log.push_back(t);
        return Done[t] = r;
    }
};

} // namespace

std::vector<SigId> NormalizeRecGroups(Signals &s, std::span<const SigId> roots) {
    AliasDissolver dissolver(s, roots);
    std::vector<SigId> dissolved(roots.begin(), roots.end());
    if (!dissolver.Aliases.empty())
        for (SigId &r : dissolved) r = dissolver.Go(r);

    Partitioner partitioner(s);
    for (const SigId r : dissolved) partitioner.Discover(r, Partitioner::None);
    for (uint32_t i = 0; i < partitioner.Projs.size(); ++i) partitioner.Discover(s.DefinitionOf(partitioner.Projs[i]), i);
    partitioner.Partition();
    std::vector<SigId> out;
    out.reserve(dissolved.size());
    for (const SigId r : dissolved) out.push_back(partitioner.Build(r));
    return out;
}

} // namespace faustlens
