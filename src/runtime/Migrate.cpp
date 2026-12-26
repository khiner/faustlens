#include "runtime/Migrate.h"

#include "runtime/Instance.h"
#include "signal/ContentHash.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <map>

namespace faustlens {

namespace {

bool IsSum(const Signals &s, SigId id) {
    return s.KindOf(id) == SigKind::BinOp && (BinOpCode(s.Get(id).Form) == BinOpCode::Add || BinOpCode(s.Get(id).Form) == BinOpCode::Sub);
}
bool IsProduct(const Signals &s, SigId id) { return s.KindOf(id) == SigKind::BinOp && BinOpCode(s.Get(id).Form) == BinOpCode::Mul; }
// A constant or a control's value.
bool IsCoefficient(const Signals &s, SigId id) { return s.Order(id) <= 2; }

// The operands of a whole sum or product, the definition of a recursive signal, or the children of another node.
std::vector<SigId> Operands(const Signals &s, SigId id) {
    if (s.KindOf(id) == SigKind::Proj) return {s.DefinitionOf(id)};
    const auto grouped = IsSum(s, id) ? IsSum : IsProduct(s, id) ? IsProduct : nullptr;
    if (!grouped) return {s.Children(id).begin(), s.Children(id).end()};
    std::vector<SigId> out;
    FlatSet<SigId> seen;
    std::vector<SigId> work{id};
    while (!work.empty()) {
        const SigId n = work.back();
        work.pop_back();
        if (!seen.Insert(n)) continue;
        if (!grouped(s, n)) out.push_back(n);
        else
            for (uint32_t i = s.Get(n).ChildCount; i-- > 0;) work.push_back(s.Child(n, i));
    }
    return out;
}

// Hash how recursive signals read their own past.
struct FeedbackHasher {
    const Signals &S;
    ContentHasher &Content;
    // The lowest and highest recursive signals in each node's expression, which rule out most nodes for a given signal.
    struct Range {
        SigId Lo = NoSig, Hi = 0;
    };
    FlatMap<SigId, Range> Ranges;

    Range RangeOf(SigId id) {
        if (S.KindOf(id) == SigKind::Proj) return {id, id};
        if (S.Get(id).ChildCount == 0 || S.KindOf(id) == SigKind::Rec) return {};
        if (const Range *known = Ranges.Find(id)) return *known;
        Range r;
        for (const SigId c : S.Children(id)) {
            const Range k = RangeOf(c);
            r = {std::min(r.Lo, k.Lo), std::max(r.Hi, k.Hi)};
        }
        return Ranges[id] = r;
    }

    // Return 0 if the signal's definition does not read it directly.
    // Terms without the signal are left out, so the result does not depend on the input.
    // Coefficients and delay lengths count only when exact.
    uint64_t Of(SigId self, bool exact) {
        FlatMap<SigId, uint64_t> memo;
        const auto hash = [&](auto &&hash, SigId id) -> uint64_t {
            if (id == self) return 1;
            if (const Range r = RangeOf(id); self < r.Lo || self > r.Hi) return 0;
            if (const uint64_t *known = memo.Find(id)) return *known;
            uint64_t sum = 0, mixed = Mix(uint64_t(S.KindOf(id)), S.Get(id).Form);
            for (const SigId c : S.Children(id)) {
                const uint64_t h = hash(hash, c);
                sum += h;
                mixed = Mix(mixed, h == 0 && exact && IsCoefficient(S, c) ? Content(c) : h);
            }
            return memo[id] = sum == 0 || IsSum(S, id) ? sum : mixed;
        };
        return S.KindOf(self) == SigKind::Proj ? hash(hash, S.DefinitionOf(self)) : 0;
    }
};

// Walk the new signals from their outputs, pairing each with the old signal in the matching position.
struct Matcher {
    const Signals &A, &B; // old and new
    ContentHasher OldContent{A}, NewContent{B};
    std::vector<SigId> To; // the old signal paired with each new one, or NoSig
    std::vector<uint8_t> Visited; // new signals whose operands have been queued
    std::vector<uint8_t> Used; // old recursive signals paired with a new one that reads its past in the same way
    FlatSet<uint64_t> Had; // recursive signals of the old program, by content
    struct Candidate {
        SigId Old;
        uint64_t Exact; // its feedback with coefficients
    };
    std::map<uint64_t, std::vector<Candidate>> Missing; // those that the new program lacks, by feedback without coefficients
    FeedbackHasher OldFeedback{A, OldContent}, NewFeedback{B, NewContent};
    // Visit pairs below a recursive signal that reads its past as its partner does before other pairs,
    // and new signals without a partner last.
    enum Trust { Confirmed, Positional, Alone, TrustCount };
    std::deque<std::pair<SigId, SigId>> Queues[TrustCount];
    Trust Now = Positional; // the trust in the pair being visited

    Matcher(const Lowered &from, const Lowered &to) : A(from.Sigs), B(to.Sigs), To(B.Size(), NoSig), Visited(B.Size(), 0), Used(A.Size(), 0) {
        FlatSet<uint64_t> kept;
        const std::vector<SigId> old = Recursive(A, from.Roots);
        for (const SigId a : old) Had.Insert(OldContent(a));
        for (const SigId b : Recursive(B, to.Roots)) kept.Insert(NewContent(b));
        for (const SigId a : old)
            if (!kept.contains(OldContent(a))) Missing[OldFeedback.Of(a, false)].push_back({a, OldFeedback.Of(a, true)});

        InOrder(from.Roots, to.Roots);
        for (;;) {
            const auto queue = std::ranges::find_if(Queues, [](const auto &q) { return !q.empty(); });
            if (queue == std::end(Queues)) break;
            Now = Trust(queue - Queues);
            const auto [a, b] = queue->front();
            queue->pop_front();
            Visit(a, b);
        }
    }

    void Push(SigId a, SigId b) { Queues[a == NoSig ? Alone : Now].emplace_back(a, b); }

    static std::vector<SigId> Recursive(const Signals &s, std::span<const SigId> roots) {
        std::vector<SigId> out;
        Reachable(s, roots, [&](SigId id) {
            if (s.KindOf(id) == SigKind::Proj) out.push_back(id);
            return true;
        });
        return out;
    }

    bool SameKind(SigId a, SigId b) const { return a != NoSig && A.KindOf(a) == B.KindOf(b); }

    void Visit(SigId a, SigId b) {
        const bool alone = Now == Alone, recursive = B.KindOf(b) == SigKind::Proj;
        // State below a signal that both programs contain matches by content.
        const bool same = recursive ? Had.contains(NewContent(b)) : !alone && OldContent(a) == NewContent(b);
        if (recursive && !same && !Visited[b]) a = Moved(a, b);
        // Keep the first partner of the same kind.
        // Without one, a delay line still continues the history of the signal that fed it.
        if (To[b] == NoSig || (!SameKind(To[b], b) && SameKind(a, b))) To[b] = a;
        if (Visited[b]) return;
        if (!alone && !same && !SameKind(a, b)) return Push(NoSig, b);
        Visited[b] = 1;
        if (same) return;
        const std::vector<SigId> y = Operands(B, b);
        if (!SameKind(a, b)) InOrder({}, y);
        else if (IsSum(B, b) || IsProduct(B, b)) AnyOrder(Operands(A, a), y);
        else InOrder(Operands(A, a), y);
    }

    void InOrder(std::span<const SigId> x, std::span<const SigId> y) {
        for (size_t i = 0; i < y.size(); ++i) Push(i < x.size() ? x[i] : NoSig, y[i]);
    }

    // Pair operands with equal content, then those with equal coefficients or delay lengths, and then each kind in order.
    void AnyOrder(std::vector<SigId> x, std::vector<SigId> y) {
        for (int tier = 0; tier < 3; ++tier) {
            const auto key = [&](const Signals &s, ContentHasher &content, SigId id) {
                if (tier == 0) return content(id);
                uint64_t h = uint64_t(s.KindOf(id));
                if (tier == 1)
                    for (const SigId c : s.Children(id))
                        if (IsCoefficient(s, c)) h = Mix(h, content(c));
                return h;
            };
            std::map<uint64_t, std::vector<size_t>> at;
            for (size_t i = x.size(); i-- > 0;)
                if (x[i] != NoSig) at[key(A, OldContent, x[i])].push_back(i);
            for (SigId &b : y) {
                if (b == NoSig) continue;
                const auto it = at.find(key(B, NewContent, b));
                if (it == at.end() || it->second.empty()) continue;
                Push(std::exchange(x[it->second.back()], NoSig), std::exchange(b, NoSig));
                it->second.pop_back();
            }
        }
        for (const SigId b : y)
            if (b != NoSig) Push(NoSig, b);
    }

    // Return a, unless b reads its past differently from a but like a recursive signal that is missing elsewhere.
    SigId Moved(SigId a, SigId b) {
        const uint64_t feedback = NewFeedback.Of(b, false);
        if (feedback == 0) return a;
        SigId found = a != NoSig && OldFeedback.Of(a, false) == feedback ? a : NoSig;
        if (found == NoSig) {
            const uint64_t exact = NewFeedback.Of(b, true);
            for (const Candidate &c : Missing[feedback]) {
                if (Used[c.Old] || (found != NoSig && c.Exact != exact)) continue;
                found = c.Old;
                if (c.Exact == exact) break;
            }
        }
        if (found == NoSig) {
            if (a != NoSig) Now = Positional;
            return a;
        }
        Now = Confirmed;
        Used[found] = 1;
        return found;
    }
};

bool Carried(const Field &f) { return f.Loop == NoLoop && f.Sig != NoSig && (f.Kind == FieldKind::Delay || f.Kind == FieldKind::Perm); }

bool IsIota(const Field &f) { return f.Kind == FieldKind::Perm && f.Sig == NoSig && f.Loop == NoLoop; }

int32_t IotaOf(const Plan &p, const Instance &in) {
    for (uint32_t f = 0; f < p.Fields.size(); ++f)
        if (IsIota(p.Fields[f])) return in.FieldState(f)[0].I;
    return 0;
}

// Return the slot k frames before the write head for either delay layout.
uint32_t Slot(const Field &f, int32_t iota, uint32_t k) {
    if (!f.Ring) return k;
    return uint32_t(iota - int32_t(k)) & (f.Extent - 1);
}

// Limit a value to those that the compiler assumed the field holds, because it omits checks that they satisfy.
Scalar Admit(const Field &f, Scalar v) {
    const double x = f.Nature == Nature::Int ? v.I : v.D;
    const double y = std::isfinite(x) ? std::clamp(x, f.Lo, f.Hi) : std::clamp(0.0, f.Lo, f.Hi);
    if (f.Nature == Nature::Int) v.I = int32_t(y);
    else v.D = y;
    return v;
}

} // namespace

StateTransfer MatchState(const Lowered &from, const Lowered &to) {
    Matcher matcher(from, to);
    // One signal can own both history and scalar state.
    std::map<std::pair<uint64_t, FieldKind>, uint32_t> by_content;
    std::map<std::pair<SigId, FieldKind>, uint32_t> by_signal;
    for (uint32_t f = 0; f < from.Plan.Fields.size(); ++f) {
        const Field &old = from.Plan.Fields[f];
        if (!Carried(old)) continue;
        by_content.try_emplace({matcher.OldContent(old.Sig), old.Kind}, f);
        by_signal.try_emplace({old.Sig, old.Kind}, f);
    }
    StateTransfer transfer;
    for (uint32_t f = 0; f < to.Plan.Fields.size(); ++f) {
        const Field &field = to.Plan.Fields[f];
        if (!Carried(field)) continue;
        if (const auto same = by_content.find({matcher.NewContent(field.Sig), field.Kind}); same != by_content.end()) {
            transfer.Fields.push_back({same->second, f, true});
            continue;
        }
        // Several new signals can continue one old signal, as when identical filters stop being identical.
        const auto paired = by_signal.find({matcher.To[field.Sig], field.Kind});
        if (paired != by_signal.end() && from.Plan.Fields[paired->second].Nature == field.Nature) transfer.Fields.push_back({paired->second, f, false});
        else ++transfer.Fresh;
    }
    return transfer;
}

void TransferState(const StateTransfer &transfer, const Instance &from, Instance &to) {
    const int32_t old_iota = IotaOf(from.Plan, from), new_iota = IotaOf(to.Plan, to);
    for (const FieldTransfer &t : transfer.Fields) {
        const Field &old = from.Plan.Fields[t.Old], &field = to.Plan.Fields[t.New];
        const std::span<const Scalar> source = from.FieldState(t.Old);
        const std::span<Scalar> target = to.FieldState(t.New);
        const uint32_t shared = std::min(old.Extent, field.Extent);
        for (uint32_t k = 0; k < shared; ++k) {
            const Scalar v = source[Slot(old, old_iota, k)];
            target[Slot(field, new_iota, k)] = t.Exact ? v : Admit(field, v);
        }
        for (uint32_t k = shared; k < field.Extent; ++k) target[Slot(field, new_iota, k)] = Scalar{};
    }
}

} // namespace faustlens
