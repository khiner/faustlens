#include "signal/RecGroups.h"

#include "signal/Simplify.h"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace faustlens {
namespace {

bool IsProj(const Signals &s, SigId id) { return s.KindOf(id) == SigKind::Proj; }

// Give the nodes built for one original node that node's source origin.
struct Carry {
    Signals &S;
    ValueId Saved;
    Carry(Signals &s, SigId from) : S(s), Saved(s.OriginNow) { S.OriginNow = s.OriginOf(from); }
    ~Carry() { S.OriginNow = Saved; }
};

// The definition a projection reads.
SigId DefOf(const Signals &s, SigId proj) { return s.Child(s.Child(proj, 0), s.Get(proj).Payload); }

// A member defined as y@n with literal n, or as another projection, needs no storage.
// Each read of it is replaced by a read of y delayed n samples further.
struct AliasDissolver {
    struct Alias {
        SigId Payload;
        int32_t Amount;
    };

    Signals &S;
    std::unordered_map<SigId, Alias> Aliases;
    std::unordered_map<SigId, SigId> Done;

    AliasDissolver(Signals &s, std::span<const SigId> roots) : S(s) {
        std::unordered_map<SigId, Alias> raw;
        Reachable(S, roots, [&](SigId id) {
            if (!IsProj(S, id)) return true;
            const SigId group = S.Child(id, 0);
            if (S.Get(id).Payload >= S.Get(group).ChildCount) return true;
            const SigId def = DefOf(S, id);
            if (IsProj(S, def)) {
                raw.emplace(id, Alias{def, 0});
            } else if (S.KindOf(def) == SigKind::Delay && S.IsInt(S.Child(def, 1))) {
                const int32_t amount = S.IntValue(S.Child(def, 1));
                if (amount >= 1) raw.emplace(id, Alias{S.Child(def, 0), amount});
                else if (amount == 0 && IsProj(S, S.Child(def, 0))) raw.emplace(id, Alias{S.Child(def, 0), 0});
            }
            return true;
        });

        // An alias whose payload contains the alias, directly or through other aliases, is a delay loop and is not replaced.
        std::unordered_map<SigId, std::vector<SigId>> mentions;
        for (const auto &[alias, a] : raw) {
            std::unordered_set<SigId> seen;
            std::vector<SigId> work{a.Payload};
            while (!work.empty()) {
                const SigId n = work.back();
                work.pop_back();
                if (!seen.insert(n).second) continue;
                if (raw.contains(n)) mentions[alias].push_back(n);
                if (IsProj(S, n)) continue;
                for (const SigId c : S.Children(n)) work.push_back(c);
            }
        }
        for (const auto &[alias, a] : raw) {
            std::unordered_set<SigId> seen;
            std::vector<SigId> work = mentions[alias];
            bool cyclic = false;
            while (!work.empty() && !cyclic) {
                const SigId n = work.back();
                work.pop_back();
                cyclic = n == alias;
                if (cyclic || !seen.insert(n).second) continue;
                if (const auto it = mentions.find(n); it != mentions.end()) work.insert(work.end(), it->second.begin(), it->second.end());
            }
            if (!cyclic) Aliases.emplace(alias, a);
        }
    }

    SigId Delayed(SigId payload, SigId amount) { return S.Make(SigKind::Delay, {Go(payload), amount}); }

    SigId Go(SigId id) {
        if (const auto it = Done.find(id); it != Done.end()) return it->second;
        const std::vector<SigId> old(S.Children(id).begin(), S.Children(id).end());
        const Carry carry(S, id);

        if (S.KindOf(id) == SigKind::Rec) {
            const SigId g = S.OpenRec();
            Done[id] = g;
            std::vector<SigId> branches;
            branches.reserve(old.size());
            for (const SigId b : old) branches.push_back(Go(b));
            return Done[id] = S.CloseRec(g, branches);
        }

        if (const auto a = Aliases.find(id); a != Aliases.end()) {
            const Alias alias = a->second;
            return Done[id] = alias.Amount == 0 ? Go(alias.Payload) : Delayed(alias.Payload, S.MakeInt(alias.Amount));
        }

        // A delay of an alias becomes one delay of the payload by the sum of both amounts.
        if (S.KindOf(id) == SigKind::Delay) {
            if (const auto a = Aliases.find(old[0]); a != Aliases.end()) {
                const Alias alias = a->second;
                return Done[id] = Delayed(alias.Payload, SimpBinOp(S, BinOpCode::Add, S.MakeInt(alias.Amount), Go(old[1])));
            }
        }

        std::vector<SigId> kids;
        kids.reserve(old.size());
        for (const SigId c : old) kids.push_back(Go(c));
        return Done[id] = S.Rebuild(id, kids);
    }
};

// The recursion graph has one node per projection and an edge to each projection its definition contains.
struct Partitioner {
    Signals &S;
    // Live projections in discovery order, with the projections each definition reads.
    std::vector<SigId> Projs;
    std::unordered_map<SigId, std::vector<SigId>> Reads;
    // Reads through no delayed operand determine the member order inside a group.
    std::unordered_map<SigId, std::unordered_set<SigId>> Instant;
    std::unordered_map<SigId, uint32_t> ComponentOf;
    std::vector<std::vector<SigId>> Members;
    std::vector<uint8_t> Built;
    std::unordered_map<SigId, SigId> Done;
    // Non-projection memo keys in insertion order, to erase the entries built for a discarded duplicate group.
    std::vector<SigId> Log;
    std::unordered_map<uint64_t, SigId> Canonical;

    explicit Partitioner(Signals &s) : S(s) {}

    // Only the operand a delay shifts is read from an earlier sample.
    bool Delayed(SigId t, uint32_t k) const {
        switch (S.KindOf(t)) {
            case SigKind::Delay: return k == 0 && S.IsInt(S.Child(t, 1)) && S.IntValue(S.Child(t, 1)) >= 1;
            case SigKind::Delay1: return k == 0;
            case SigKind::Prefix: return k == 1;
            default: return false;
        }
    }

    void Discover(SigId start, SigId from) {
        // A shared projection can be read both ways, so each node is visited once per context.
        std::unordered_map<SigId, uint8_t> seen;
        std::vector<std::pair<SigId, bool>> stack{{start, false}};
        while (!stack.empty()) {
            const auto [t, delayed] = stack.back();
            stack.pop_back();
            const uint8_t bit = delayed ? 2 : 1;
            if (seen[t] & bit) continue;
            seen[t] |= bit;
            if (IsProj(S, t)) {
                if (from != NoSig) {
                    Reads[from].push_back(t);
                    if (!delayed) Instant[from].insert(t);
                }
                if (Reads.try_emplace(t).second) Projs.push_back(t);
                continue;
            }
            const auto kids = S.Children(t);
            for (uint32_t k = 0; k < kids.size(); ++k) stack.emplace_back(kids[k], Delayed(t, k));
        }
    }

    void Partition() {
        std::unordered_map<SigId, int32_t> index, low;
        std::unordered_set<SigId> on_stack;
        std::vector<SigId> open;
        struct Frame {
            SigId Proj;
            size_t Next;
        };
        std::vector<Frame> frames;
        int32_t counter = 0;
        for (const SigId root : Projs) {
            if (index.contains(root)) continue;
            frames.push_back({root, 0});
            while (!frames.empty()) {
                const SigId p = frames.back().Proj;
                if (frames.back().Next == 0) {
                    index[p] = low[p] = counter++;
                    open.push_back(p);
                    on_stack.insert(p);
                }
                const std::vector<SigId> &reads = Reads[p];
                if (frames.back().Next < reads.size()) {
                    const SigId q = reads[frames.back().Next++];
                    if (!index.contains(q)) frames.push_back({q, 0});
                    else if (on_stack.contains(q)) low[p] = std::min(low[p], index[q]);
                    continue;
                }
                if (low[p] == index[p]) {
                    Members.emplace_back();
                    SigId m;
                    do {
                        m = open.back();
                        open.pop_back();
                        on_stack.erase(m);
                        ComponentOf[m] = uint32_t(Members.size() - 1);
                        Members.back().push_back(m);
                    } while (m != p);
                    Order(Members.back());
                }
                frames.pop_back();
                if (!frames.empty()) low[frames.back().Proj] = std::min(low[frames.back().Proj], low[p]);
            }
        }
        Built.assign(Members.size(), 0);
    }

    // Order members by definition creation, then place a member after the members it reads at the current sample.
    void Order(std::vector<SigId> &members) const {
        std::ranges::sort(members, [&](SigId a, SigId b) { return DefOf(S, a) < DefOf(S, b); });
        if (members.size() < 2) return;
        const std::unordered_set<SigId> inside(members.begin(), members.end());
        std::vector<SigId> ordered;
        std::unordered_set<SigId> placed;
        for (bool progress = true; ordered.size() < members.size() && progress;) {
            progress = false;
            for (const SigId m : members) {
                if (placed.contains(m)) continue;
                bool ready = true;
                if (const auto it = Instant.find(m); it != Instant.end())
                    for (const SigId q : it->second) ready = ready && (q == m || !inside.contains(q) || placed.contains(q));
                if (!ready) continue;
                placed.insert(m);
                ordered.push_back(m);
                progress = true;
            }
        }
        if (ordered.size() == members.size()) members = std::move(ordered);
    }

    bool ReachesSelf(SigId def, SigId self) const {
        std::unordered_set<SigId> seen;
        std::vector<SigId> stack{def};
        while (!stack.empty()) {
            const SigId t = stack.back();
            stack.pop_back();
            if (t == self) return true;
            if (!seen.insert(t).second || IsProj(S, t)) continue;
            for (const SigId c : S.Children(t)) stack.push_back(c);
        }
        return false;
    }

    void BuildComponent(uint32_t c) {
        const std::vector<SigId> members = Members[c];
        if (members.size() == 1 && !ReachesSelf(DefOf(S, members[0]), members[0])) {
            Done[members[0]] = Build(DefOf(S, members[0]));
            return;
        }
        // Register the projections before the definitions so internal references resolve.
        const Carry carry(S, S.Child(members[0], 0));
        const size_t mark = Log.size();
        const SigId open = S.OpenRec();
        for (uint32_t j = 0; j < members.size(); ++j) Done[members[j]] = S.Make(SigKind::Proj, 0, j, 0, {open});
        std::vector<SigId> defs;
        defs.reserve(members.size());
        for (const SigId m : members) defs.push_back(Build(DefOf(S, m)));
        SigId group = S.CloseRec(open, defs);
        // Groups that are structurally equal after partitioning are one node.
        const auto [canonical, fresh] = Canonical.try_emplace(S.ContentHash(group), group);
        if (!fresh) group = canonical->second;
        if (group == open) return;
        for (size_t i = mark; i < Log.size(); ++i) Done.erase(Log[i]);
        Log.resize(mark);
        for (uint32_t j = 0; j < members.size(); ++j) Done[members[j]] = S.Make(SigKind::Proj, 0, j, 0, {group});
    }

    SigId Build(SigId t) {
        if (const auto it = Done.find(t); it != Done.end()) return it->second;
        if (IsProj(S, t)) {
            const uint32_t c = ComponentOf.at(t);
            if (!Built[c]) {
                Built[c] = 1;
                BuildComponent(c);
            }
            return Done.at(t);
        }
        const std::vector<SigId> old(S.Children(t).begin(), S.Children(t).end());
        const Carry carry(S, t);
        std::vector<SigId> kids;
        kids.reserve(old.size());
        for (const SigId c : old) kids.push_back(Build(c));
        const SigId r = kids == old ? t : S.Rebuild(t, kids);
        Done[t] = r;
        Log.push_back(t);
        return r;
    }
};

} // namespace

std::vector<SigId> NormalizeRecGroups(Signals &s, std::span<const SigId> roots) {
    AliasDissolver dissolver(s, roots);
    std::vector<SigId> dissolved(roots.begin(), roots.end());
    if (!dissolver.Aliases.empty())
        for (SigId &r : dissolved) r = dissolver.Go(r);

    Partitioner partitioner(s);
    for (const SigId r : dissolved) partitioner.Discover(r, NoSig);
    for (size_t i = 0; i < partitioner.Projs.size(); ++i) {
        const SigId p = partitioner.Projs[i];
        partitioner.Discover(DefOf(s, p), p);
    }
    partitioner.Partition();
    std::vector<SigId> out;
    out.reserve(dissolved.size());
    for (const SigId r : dissolved) out.push_back(partitioner.Build(r));
    return out;
}

} // namespace faustlens
