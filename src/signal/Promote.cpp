#include "signal/Promote.h"

#include "signal/Rewrite.h"
#include "signal/Simplify.h"
#include "signal/Type.h"

#include <span>
#include <vector>

namespace faustlens {
namespace {

struct Promoter {
    Signals &S;
    const std::vector<Nature> &Nat;

    // Index nature by the original node id.
    SigId operator()(SigId id, std::span<const SigId> p) {
        const Node n = S.Get(id); // Copy before rewriting grows the arena.
        const auto nature = [&](uint32_t i) { return Nat[S.Child(id, i)]; };
        const auto to = [&](Nature want, uint32_t i) {
            if (nature(i) == want) return p[i];
            return want == Nature::Real ? SimpFloatCast(S, p[i]) : SimpIntCast(S, p[i]);
        };
        const auto to_int = [&](uint32_t i) { return to(Nature::Int, i); };

        switch (S.KindOf(id)) {
            case SigKind::BinOp: {
                const BinOpCode b = BinOpCode(n.Form);
                const Nature want = IsBitwise(b) ? Nature::Int : b == BinOpCode::Div ? Nature::Real : Join(nature(0), nature(1));
                const SigId x = to(want, 0), y = to(want, 1);
                if (b == BinOpCode::Rem && want == Nature::Real) return S.Make(SigKind::Extended, uint8_t(Ext::Fmod), 0, 0, {x, y});
                return S.MakeBin(b, x, y);
            }

            case SigKind::Prefix: {
                const Nature want = Join(nature(0), nature(1));
                const SigId x = to(want, 0), y = to(want, 1);
                return S.Rebuild(id, {x, y});
            }

            case SigKind::Select2: {
                const Nature want = Join(nature(1), nature(2));
                const SigId sel = to_int(0), x = to(want, 1), y = to(want, 2);
                return S.Rebuild(id, {sel, x, y});
            }

            case SigKind::IntCast: return to_int(0);
            case SigKind::FloatCast: return to(Nature::Real, 0);

            case SigKind::Delay:
            case SigKind::RDTbl:
            case SigKind::SoundfileLength:
            case SigKind::SoundfileRate: return S.Rebuild(id, {p[0], to_int(1)});
            case SigKind::SoundfileBuffer: {
                const SigId part = to_int(2), index = to_int(3);
                return S.Rebuild(id, {p[0], p[1], part, index});
            }

            case SigKind::WRTbl: {
                if (p.size() == 2) return S.Rebuild(id, p);
                const SigId written = to(nature(1), 3), index = to_int(2);
                return S.Rebuild(id, {p[0], p[1], index, written});
            }

            case SigKind::VBargraph:
            case SigKind::HBargraph: return S.Rebuild(id, {p[0], p[1], to(Nature::Real, 2)});

            case SigKind::Extended: {
                Nature want = KeepsNature(Ext(n.Form)) ? Nature::Int : Nature::Real;
                for (uint32_t i = 0; i < p.size(); ++i) want = Join(want, nature(i));
                std::vector<SigId> cast;
                cast.reserve(p.size());
                for (uint32_t i = 0; i < p.size(); ++i) cast.push_back(to(want, i));
                return S.Rebuild(id, cast);
            }

            default: return S.Rebuild(id, p);
        }
    }
};

// An integer index computed from a float is clamped even when its interval is in range.
// Compiled float arithmetic can round past a proven bound, and the conversion turns one ulp into a whole unit.
// Comparisons are exact, a control is a stored value, and delays, selections and table reads have the range of their operand.
struct FloatFed {
    const Signals &S;
    const std::vector<Nature> &Nat;
    FlatMap<SigId, bool> Memo;

    bool IsReal(SigId id) const { return S.KindOf(id) != SigKind::Rec && Nat[id] == Nature::Real; }

    bool operator()(SigId index) {
        if (const bool *known = Memo.Find(index)) return *known;
        if (IsReal(index)) return Memo[index] = true;
        std::vector<SigId> todo{index};
        FlatSet<SigId> seen;
        while (!todo.empty()) {
            const SigId t = todo.back();
            todo.pop_back();
            if (!seen.Insert(t) || IsReal(t)) continue;
            if (const bool *known = Memo.Find(t)) {
                if (*known) return Memo[index] = true;
                continue;
            }
            const auto kids = S.Children(t);
            const auto walk = [&](std::span<const SigId> operands) {
                for (const SigId u : operands) {
                    if (IsReal(u)) return true;
                    todo.push_back(u);
                }
                return false;
            };
            switch (S.KindOf(t)) {
                case SigKind::BinOp:
                    if (IsComparison(BinOpCode(S.Get(t).Form))) continue;
                    break;
                case SigKind::Delay:
                case SigKind::RDTbl: todo.push_back(kids[0]); continue;
                case SigKind::Select2: todo.insert(todo.end(), kids.begin() + 1, kids.end()); continue;
                case SigKind::IntCast:
                    if (IsControl(S.KindOf(kids[0]))) continue;
                    break;
                case SigKind::Button:
                case SigKind::Checkbox:
                case SigKind::VSlider:
                case SigKind::HSlider:
                case SigKind::NumEntry: continue;
                case SigKind::VBargraph:
                case SigKind::HBargraph:
                    if (walk(kids.subspan(2, 1))) return Memo[index] = true;
                    continue;
                // A projection is followed to every definition of its group.
                case SigKind::Proj: todo.push_back(kids[0]); continue;
                default: break;
            }
            if (walk(kids)) return Memo[index] = true;
        }
        for (const SigId t : seen)
            if (!IsReal(t)) Memo[t] = false;
        return false;
    }
};

SigId Clamp(Signals &s, SigId i, SigId size_sig, const Interval &idx, bool float_fed) {
    if (size_sig == NoSig || !s.IsInt(size_sig)) return i;
    const int32_t size = s.IntValue(size_sig);
    if (size <= 0) return i;
    // Use hi < size because modulo can infer nexttoward(size, 0) as the upper bound.
    if (!float_fed && !idx.IsEmpty() && idx.Lo >= 0 && idx.Hi < size) return i;
    // Return an index already clamped for this size unchanged, so normalizing a normalized graph changes nothing.
    const auto is = [&s](SigId x, Ext e) { return s.KindOf(x) == SigKind::Extended && Ext(s.Get(x).Form) == e; };
    const auto is_int = [&s](SigId x, int32_t v) { return s.IsInt(x) && s.IntValue(x) == v; };
    if (is(i, Ext::Max) && is_int(s.Child(i, 0), 0) && is(s.Child(i, 1), Ext::Min) && is_int(s.Child(s.Child(i, 1), 1), size - 1)) return i;
    const SigId lo = SimpExtended(s, Ext::Min, {i, s.MakeInt(size - 1)});
    return SimpExtended(s, Ext::Max, {s.MakeInt(0), lo});
}

} // namespace

std::vector<SigId> Promote(Signals &s, Types &types, std::span<const SigId> roots) { return Rewrite(s, roots, Promoter{s, types.Natures(roots)}); }

std::vector<SigId> ClampTables(Signals &s, Types &types, std::span<const SigId> roots) {
    // Check only preexisting indices so newly inserted clamps are excluded.
    const std::vector<Interval> &iv = types.Intervals(roots);
    const std::vector<Nature> &nat = types.Natures(roots);
    // Natures cover the nodes that existed before the rewrite, which are the only ones the walk visits.
    FloatFed float_fed{s, nat, {}};
    return Rewrite(s, roots, [&s, &iv, &float_fed](SigId id, std::span<const SigId> k) {
        switch (s.KindOf(id)) {
            case SigKind::RDTbl: {
                const SigId size = s.KindOf(k[0]) == SigKind::WRTbl ? s.Child(k[0], 0) : NoSig;
                const SigId index = s.Child(id, 1);
                return s.Make(SigKind::RDTbl, {k[0], Clamp(s, k[1], size, iv[index], float_fed(index))});
            }
            case SigKind::WRTbl: {
                if (k.size() != 4) break;
                const SigId index = s.Child(id, 2);
                return s.Rebuild(id, {k[0], k[1], Clamp(s, k[2], k[0], iv[index], float_fed(index)), k[3]});
            }
            default: break;
        }
        return s.Rebuild(id, k);
    });
}

} // namespace faustlens
