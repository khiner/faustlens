#include "signal/Type.h"

#include "signal/Components.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <utility>

namespace faustlens {

bool KeepsNature(Ext e) {
    switch (e) {
        case Ext::Abs:
        case Ext::Min:
        case Ext::Max:
        case Ext::Pow:
        // Preserve the missing asin floatCast in reference asinprim.hh.
        case Ext::Asin: return true;
        default: return false;
    }
}

namespace {

Nature NatureOf(const Signals &s, const std::vector<Nature> &of, SigId id) {
    const Node &n = s.Get(id);
    const auto kid = [&](uint32_t i) { return of[s.Child(id, i)]; };
    switch (s.KindOf(id)) {
        case SigKind::Real:
        case SigKind::Input:
        case SigKind::FloatCast:
        case SigKind::Button:
        case SigKind::Checkbox:
        case SigKind::VSlider:
        case SigKind::HSlider:
        case SigKind::NumEntry:
        case SigKind::VBargraph:
        case SigKind::HBargraph:
        case SigKind::SoundfileBuffer: return Nature::Real;

        // Use Form to distinguish integer and real waveform literals stored as doubles.
        case SigKind::Waveform:
        case SigKind::FConst:
        case SigKind::FVar:
        case SigKind::FFun: return n.Form == 0 ? Nature::Int : Nature::Real;

        case SigKind::Delay1:
        case SigKind::Delay:
        case SigKind::Attach:
        case SigKind::Control:
        case SigKind::RDTbl:
        case SigKind::Gen: return kid(0);
        case SigKind::WRTbl: return kid(1);
        case SigKind::Prefix: return Join(kid(0), kid(1));
        case SigKind::Select2: return Join(kid(1), kid(2));

        case SigKind::BinOp: {
            const BinOpCode b = BinOpCode(n.Form);
            if (IsComparison(b) || IsBitwise(b)) return Nature::Int;
            return b == BinOpCode::Div ? Nature::Real : Join(kid(0), kid(1));
        }
        case SigKind::Extended: {
            Nature all = KeepsNature(Ext(n.Form)) ? Nature::Int : Nature::Real;
            for (const SigId c : s.Children(id)) all = Join(all, of[c]);
            return all;
        }

        case SigKind::Proj: return n.Payload < s.Get(s.Child(id, 0)).ChildCount ? of[s.DefinitionOf(id)] : Nature::Int;
        default: return Nature::Int;
    }
}

Variability VariabilityOf(const Signals &s, const std::vector<Variability> &of, SigId id) {
    const Node &n = s.Get(id);
    const auto kid = [&](uint32_t i) { return of[s.Child(id, i)]; };
    switch (s.KindOf(id)) {
        // Delays force sample rate independently of the index expression.
        case SigKind::Waveform:
        case SigKind::Input:
        case SigKind::Delay1:
        case SigKind::Delay:
        case SigKind::Prefix:
        case SigKind::SoundfileBuffer: return Variability::Samp;

        case SigKind::Button:
        case SigKind::Checkbox:
        case SigKind::VSlider:
        case SigKind::HSlider:
        case SigKind::NumEntry:
        case SigKind::Soundfile:
        case SigKind::FVar: return Variability::Block;
        // Meter the third child at block rate or faster.
        case SigKind::VBargraph:
        case SigKind::HBargraph: return Join(kid(2), Variability::Block);
        case SigKind::SoundfileLength:
        case SigKind::SoundfileRate: return Join(kid(1), Variability::Block);

        case SigKind::Attach:
        case SigKind::Control: return kid(0);
        case SigKind::WRTbl: return n.ChildCount == 4 ? Join(kid(2), kid(3)) : Variability::Konst;

        // Assume nullary foreign functions vary per sample, as rand does.
        case SigKind::FFun:
            if (n.ChildCount == 0) return Variability::Samp;
            break;
        case SigKind::Extended:
            if (Ext(n.Form) == Ext::AssertBounds) return kid(2);
            // Bounds are compile-time constants.
            if (Ext(n.Form) == Ext::Lowest || Ext(n.Form) == Ext::Highest) return Variability::Konst;
            break;
        default: break;
    }
    Variability all = Variability::Konst;
    for (const SigId c : s.Children(id)) all = Join(all, of[c]);
    return all;
}

// Raise types from the lowest until none changes. Operands have lower ids than their readers, except the branches of a group.
template<class T> void Settle(const Signals &s, std::span<const SigId> nodes, std::vector<T> &of, T (*type)(const Signals &, const std::vector<T> &, SigId)) {
    for (bool changed = true; changed;) {
        changed = false;
        for (const SigId id : nodes) changed |= std::exchange(of[id], type(s, of, id)) != of[id];
    }
}

const Interval Top{};
constexpr double Inf = HUGE_VAL;

// Bounds describe exact arithmetic over this many samples, after which an int32 counter has wrapped.
constexpr double Horizon = 2147483648.0;

using Aff = AffineBounds;

Aff Lift(const Interval &x) { return x.IsEmpty() ? Aff{} : Aff{x.Lo, 0, x.Hi, 0, x.Lsb}; }

// An integer bound beyond int32 describes a counter that has wrapped, so it covers the whole range.
Interval Hull(const Aff &x) {
    if (x.IsEmpty()) return Interval::Empty();
    const double lo = std::min(x.Lo(0), x.Lo(Horizon)), hi = std::max(x.Hi(0), x.Hi(Horizon));
    if (x.Lsb >= 0 && (hi > 2147483647.0 || lo < -2147483648.0)) return {-2147483648.0, 2147483647.0, x.Lsb};
    return {lo, hi, x.Lsb};
}

bool LessEq(const Aff &x, const Aff &y) {
    if (x.IsEmpty()) return true;
    if (y.IsEmpty()) return false;
    return y.Lo(0) <= x.Lo(0) && y.Lo(Horizon) <= x.Lo(Horizon) && x.Hi(0) <= y.Hi(0) && x.Hi(Horizon) <= y.Hi(Horizon);
}

// Fit a line through two endpoint values, keeping a non-finite endpoint as a constant.
void Chord(double v0, double v1, double &c0, double &c1) {
    c1 = 0;
    if (!std::isfinite(v1)) c0 = v1;
    else if (!std::isfinite(v0) || v0 == v1) c0 = v0;
    else {
        c0 = v0;
        c1 = (v1 - v0) / Horizon;
    }
}

Aff Join(const Aff &x, const Aff &y) {
    if (x.IsEmpty()) return y;
    if (y.IsEmpty()) return x;
    Aff r;
    Chord(std::min(x.Lo(0), y.Lo(0)), std::min(x.Lo(Horizon), y.Lo(Horizon)), r.A0, r.A1);
    Chord(std::max(x.Hi(0), y.Hi(0)), std::max(x.Hi(Horizon), y.Hi(Horizon)), r.B0, r.B1);
    r.Lsb = std::min(x.Lsb, y.Lsb);
    return r;
}

// A constant bound that moved is first given its per-round change as a rate.
// A bound that moves again is set to the int32 limit, or to infinity for reals.
Aff Widen(const Aff &old, const Aff &fresh, bool lo, bool hi) {
    Aff r = fresh;
    if (hi) {
        if (old.B1 == fresh.B1 && old.B1 == 0 && std::isfinite(fresh.B0 - old.B0)) {
            r.B1 = fresh.B0 - old.B0;
        } else {
            r.B0 = fresh.Lsb >= 0 ? 2147483647.0 : Inf;
            r.B1 = 0;
            if (fresh.Lsb < 0) r.Lsb = std::min(fresh.Lsb, Interval::DefaultLsb);
        }
    }
    if (lo) {
        if (old.A1 == fresh.A1 && old.A1 == 0 && std::isfinite(fresh.A0 - old.A0)) {
            r.A1 = fresh.A0 - old.A0;
        } else {
            r.A0 = fresh.Lsb >= 0 ? -2147483648.0 : -Inf;
            r.A1 = 0;
            if (fresh.Lsb < 0) r.Lsb = std::min(fresh.Lsb, Interval::DefaultLsb);
        }
    }
    return r;
}

Aff Add(const Aff &x, const Aff &y) {
    if (x.IsEmpty() || y.IsEmpty()) return {};
    return {x.A0 + y.A0, x.A1 + y.A1, x.B0 + y.B0, x.B1 + y.B1, std::min(x.Lsb, y.Lsb)};
}

Aff Sub(const Aff &x, const Aff &y) {
    if (x.IsEmpty() || y.IsEmpty()) return {};
    return {x.A0 - y.B0, x.A1 - y.B1, x.B0 - y.A0, x.B1 - y.A1, std::min(x.Lsb, y.Lsb)};
}

template<class F> Aff Collapse(F f, const Aff &x) { return x.IsEmpty() ? Aff{} : Lift(f(Hull(x))); }
template<class F> Aff Collapse(F f, const Aff &x, const Aff &y) { return x.IsEmpty() || y.IsEmpty() ? Aff{} : Lift(f(Hull(x), Hull(y))); }

// A product is affine only when exactly one operand has a rate.
Aff MulDiv(const Aff &x, const Aff &y, bool divide) {
    if (x.IsEmpty() || y.IsEmpty()) return {};
    const auto op = divide ? ivl::Div : ivl::Mul;
    if (x.IsConst() == y.IsConst()) return Lift(op(Hull(x), Hull(y)));
    const auto at = [&](double t) { return op(Interval{x.Lo(t), x.Hi(t), x.Lsb}, Interval{y.Lo(t), y.Hi(t), y.Lsb}); };
    const Interval r0 = at(0), r1 = at(Horizon);
    if (r0.IsEmpty() || r1.IsEmpty()) return {};
    Aff r;
    Chord(r0.Lo, r1.Lo, r.A0, r.A1);
    Chord(r0.Hi, r1.Hi, r.B0, r.B1);
    r.Lsb = std::min(r0.Lsb, r1.Lsb);
    return r;
}

// Shift a growing bound back by the delay, then include the zero initial history.
Aff Delayed(const Aff &x, double samples) {
    const Aff zero = Lift(Interval{0, 0});
    if (x.IsEmpty()) return zero;
    Aff r = x;
    if (r.B1 >= 0) {
        r.B0 -= r.B1 * samples;
    } else {
        r.B0 = std::max(x.Hi(0), x.Hi(Horizon));
        r.B1 = 0;
    }
    if (r.A1 <= 0) {
        r.A0 -= r.A1 * samples;
    } else {
        r.A0 = std::min(x.Lo(0), x.Lo(Horizon));
        r.A1 = 0;
    }
    return Join(r, zero);
}

// Truncation preserves the rate and widens each bound by one.
Aff IntCast(const Aff &x) {
    if (x.IsEmpty()) return {};
    if (x.IsConst()) return Lift(ivl::IntCast(Hull(x)));
    return {x.A0 - 1, x.A1, x.B0 + 1, x.B1, 0};
}

Aff FloatCast(const Aff &x) {
    if (x.IsEmpty() || x.IsConst()) return x;
    Aff r = x;
    r.Lsb = std::min(x.Lsb, Interval::DefaultLsb);
    return r;
}

Aff Arithmetic(BinOpCode b, const Aff &x, const Aff &y) {
    // Index by operator, with null entries handled below.
    constexpr Interval (*Binary[])(const Interval &, const Interval &) = {
        nullptr /*Add*/, nullptr /*Sub*/, nullptr /*Mul*/, nullptr /*Div*/, ivl::Mod, ivl::Lsh, ivl::ARsh, ivl::LRsh, ivl::Gt,
        ivl::Lt,         ivl::Ge,         ivl::Le,         ivl::Eq,         ivl::Ne,  ivl::And, ivl::Or,   ivl::Xor,
    };
    static_assert(std::size(Binary) == size_t(BinOpCode::Count_));
    switch (b) {
        case BinOpCode::Add: return Add(x, y);
        case BinOpCode::Sub: return Sub(x, y);
        case BinOpCode::Mul: return MulDiv(x, y, false);
        case BinOpCode::Div: return MulDiv(x, y, true);
        default: break;
    }
    // Match the saturating intCast around shifts and bitwise operators.
    if (IsBitwise(b)) return Collapse([f = Binary[size_t(b)]](const Interval &p, const Interval &q) { return ivl::IntCast(f(p, q)); }, x, y);
    return Collapse(Binary[size_t(b)], x, y);
}

// Index by Ext, with null entries handled in Extended. Round shares the reference's rint bounds.
constexpr Interval (*Unary[])(const Interval &) = {
    ivl::Abs,           ivl::Acos,
    ivl::Acosh,         ivl::Asin,
    ivl::Asinh,         ivl::Atan,
    nullptr /*Atan2*/,  ivl::Atanh,
    ivl::Ceil,          ivl::Cos,
    ivl::Cosh,          ivl::Exp,
    ivl::Floor,         nullptr /*Fmod*/,
    ivl::Log,           ivl::Log10,
    nullptr /*Max*/,    nullptr /*Min*/,
    nullptr /*Pow*/,    nullptr /*Remainder*/,
    ivl::Rint,          ivl::Rint,
    ivl::Sin,           ivl::Sinh,
    ivl::Sqrt,          ivl::Tan,
    ivl::Tanh,          nullptr /*AssertBounds*/,
    nullptr /*Lowest*/, nullptr /*Highest*/,
};
static_assert(std::size(Unary) == size_t(Ext::Count_));

// The recursive groups that depend on each other, and the nodes that depend on them and on no later component.
struct Component {
    std::vector<SigId> Branches; // the definitions of every group, with one row each
    size_t Row = 0; // the first of those rows
    std::vector<SigId> Inner; // nodes that a branch depends on
    std::vector<SigId> Readers; // the remaining nodes, which need evaluating only once
};

// Bound recursive groups one component at a time, dependencies first.
struct IntervalSolver {
    const Signals &S;
    std::vector<Aff> &Val;
    std::vector<Aff> &Rows; // one bound per branch of each recursive group
    std::vector<uint32_t> &FirstRow; // by group id

    // Evaluate nodes whose ids ascend, so operands come first.
    void Eval(std::span<const SigId> nodes) {
        for (const SigId id : nodes) Val[id] = Eval(id);
    }

    Aff Extended(SigId id) const {
        const Ext e = Ext(S.Get(id).Form);
        const auto k = [&](uint32_t i) -> const Aff & { return Val[S.Child(id, i)]; };
        if (const auto f = e < Ext::Count_ ? Unary[size_t(e)] : nullptr) return Collapse(f, k(0));
        switch (e) {
            case Ext::Atan2: return Collapse(ivl::Atan2, k(0), k(1));
            case Ext::Fmod: return Collapse(ivl::Mod, k(0), k(1));
            case Ext::Max: return Collapse(ivl::Max, k(0), k(1));
            case Ext::Min: return Collapse(ivl::Min, k(0), k(1));
            case Ext::Pow: return Collapse(ivl::Pow, k(0), k(1));
            case Ext::Remainder: return Collapse(ivl::Remainder, k(0), k(1));
            case Ext::AssertBounds: {
                const Interval lo = Hull(k(0)), hi = Hull(k(1)), cur = Hull(k(2));
                if (lo.IsEmpty() || hi.IsEmpty()) return k(2);
                if (cur.IsEmpty()) return Lift(Interval{lo.Lo, hi.Hi});
                return Lift(Interval{std::max(cur.Lo, lo.Lo), std::min(cur.Hi, hi.Hi), cur.Lsb});
            }
            case Ext::Lowest: return Lift(Interval(Hull(k(0)).Lo));
            case Ext::Highest: return Lift(Interval(Hull(k(0)).Hi));
            default: return Lift(Top);
        }
    }

    Aff Eval(SigId id) const {
        const Node &n = S.Get(id);
        const auto k = [&](uint32_t i) -> const Aff & { return Val[S.Child(id, i)]; };
        switch (S.KindOf(id)) {
            case SigKind::Int: return Lift(ivl::IntNum(S.IntValue(id)));
            case SigKind::Real: return Lift(Singleton(S.RealValue(id)));
            case SigKind::Waveform: {
                Aff r;
                for (const double v : S.WaveformAt(n.Aux)) r = Join(r, Lift(n.Form == 0 ? ivl::IntNum(int64_t(v)) : Singleton(v)));
                return r;
            }

            // Floating-point audio may exceed [-1, 1], while soundfile samples are within it.
            case SigKind::Input: return Lift(Interval{-Inf, Inf});

            // A delay shifts a rated bound back in time, so an accumulator's bound stops moving.
            case SigKind::Delay1: return Delayed(k(0), 1);
            case SigKind::Delay: {
                const Interval amount = Hull(k(1));
                return Delayed(k(0), amount.IsEmpty() || !std::isfinite(amount.Lo) ? 0 : std::max(0.0, amount.Lo));
            }
            case SigKind::Prefix: return Join(k(0), k(1));

            case SigKind::BinOp: return Arithmetic(BinOpCode(n.Form), k(0), k(1));
            case SigKind::IntCast: return IntCast(k(0));
            case SigKind::FloatCast: return FloatCast(k(0));

            // Merge branch intervals independently of the selector.
            case SigKind::Select2: return Join(k(1), k(2));

            case SigKind::Attach:
            case SigKind::Control:
            case SigKind::Gen: return k(0);

            case SigKind::WRTbl: return n.ChildCount == 4 ? Join(k(1), k(3)) : k(1);
            case SigKind::RDTbl: return k(0);

            case SigKind::Button:
            case SigKind::Checkbox: return Lift(Interval{0, 1, 0});
            case SigKind::VSlider:
            case SigKind::HSlider:
            case SigKind::NumEntry: return Hull(k(0)).IsEmpty() ? Aff{} : Lift(ivl::Slider(Hull(k(1)), Hull(k(2)), Hull(k(3))));
            // Bargraph bounds specify display range only.
            case SigKind::VBargraph:
            case SigKind::HBargraph: return k(2);

            case SigKind::Soundfile:
            case SigKind::SoundfileLength:
            case SigKind::SoundfileRate: return Lift(Interval{0, 2147483647.0});
            case SigKind::SoundfileBuffer: return Lift(Interval{-1, 1});

            case SigKind::Extended: return Extended(id);

            case SigKind::Proj: {
                const SigId group = S.Child(id, 0);
                return n.Payload < S.Get(group).ChildCount ? Rows[FirstRow[group] + n.Payload] : Lift(Top);
            }
            default: return Lift(Top);
        }
    }

    std::span<Aff> RowsOf(const Component &c) { return std::span(Rows).subspan(c.Row, c.Branches.size()); }

    // Replace the rows by one round of evaluation and report whether every bound stayed or shrank.
    // Bounds that grow are widened when thresholds are given.
    bool Round(const Component &c, const std::vector<Aff> *thresholds = nullptr) {
        Eval(c.Inner);
        const std::span<Aff> rows = RowsOf(c);
        bool done = true;
        for (size_t i = 0; i < rows.size(); ++i) {
            Aff fresh = Val[c.Branches[i]];
            if (thresholds) fresh = WidenBranch(thresholds->empty() ? Aff{} : (*thresholds)[i], rows[i], fresh);
            done = LessEq(fresh, rows[i]) && done;
            rows[i] = fresh;
        }
        return done;
    }

    void Narrow(const Component &c) {
        for (int narrow = 0; narrow < MaxNarrowing && !Round(c); ++narrow) {}
    }

    static Aff WidenBranch(const Aff &threshold, const Aff &old, const Aff &fresh) {
        if (old.IsEmpty() || fresh.IsEmpty()) return fresh;
        const bool lo = fresh.Lo(0) < old.Lo(0) || fresh.Lo(Horizon) < old.Lo(Horizon);
        const bool hi = fresh.Hi(0) > old.Hi(0) || fresh.Hi(Horizon) > old.Hi(Horizon);
        if (!lo && !hi) return fresh;
        if (fresh.IsConst() && old.IsConst() && !threshold.IsEmpty() && threshold.IsConst()) {
            const Interval f = Hull(fresh);
            if (threshold.A0 <= f.Lo && f.Hi <= threshold.B0) {
                Aff r = fresh;
                if (lo) r.A0 = threshold.A0;
                if (hi) r.B0 = threshold.B0;
                r.Lsb = std::min(fresh.Lsb, threshold.Lsb);
                return r;
            }
        }
        return Widen(old, fresh, lo, hi);
    }

    // Test whether a positive, then a symmetric, seed encloses its own next round.
    // Return tightened bounds from such a seed, or nothing.
    std::vector<Aff> Thresholds(const Component &c) {
        constexpr double Big = 1073741824.0;
        for (const Interval &seed : {Interval{0, Big, 0}, Interval{-Big, Big, 0}}) {
            std::ranges::fill(RowsOf(c), Lift(seed));
            if (!Round(c)) continue;
            Narrow(c);
            const std::span<Aff> rows = RowsOf(c);
            return {rows.begin(), rows.end()};
        }
        return {};
    }

    void Solve(const Component &c) {
        const std::vector<Aff> thresholds = Thresholds(c);
        std::ranges::fill(RowsOf(c), Aff{});
        bool done = false;
        for (int round = 1; !done && round <= MaxRounds; ++round) done = Round(c, round > WidenAfter ? &thresholds : nullptr);
        if (done) Narrow(c);
        else std::ranges::fill(RowsOf(c), Lift(Interval{-Inf, Inf}));
        // Evaluate every node against the final rows.
        Eval(c.Inner);
        Eval(c.Readers);
    }

    static constexpr int WidenAfter = 8, MaxNarrowing = 3, MaxRounds = 1000;

    // Infer nodes that depend only on each other and on nodes already inferred.
    void Infer(std::span<const SigId> nodes) {
        // The group of each new recursive node, as an index into groups.
        constexpr uint32_t None = Components::None;
        std::vector<uint32_t> group_at(S.Size(), None);
        std::vector<SigId> groups;
        for (const SigId id : nodes) {
            if (S.KindOf(id) != SigKind::Rec) continue;
            group_at[id] = uint32_t(groups.size());
            groups.push_back(id);
        }
        const auto group_of = [&](SigId id) { return S.KindOf(id) == SigKind::Proj ? group_at[S.Child(id, 0)] : None; };

        // A group depends on the groups whose projections its branches reach.
        std::vector<uint8_t> recursive(S.Size(), 0);
        for (const SigId id : nodes) {
            if (S.KindOf(id) == SigKind::Rec) continue;
            recursive[id] = group_of(id) != None;
            if (S.KindOf(id) != SigKind::Proj)
                for (const SigId c : S.Children(id)) recursive[id] |= recursive[c];
        }
        std::vector<std::vector<uint32_t>> reads(groups.size());
        IdSet seen(S.Size());
        std::vector<SigId> stack;
        const auto walk = [&](SigId group, auto visit) {
            stack.assign_range(S.Children(group));
            Walk(S, stack, [&](SigId id) { return visit(id) && S.KindOf(id) != SigKind::Proj; });
        };
        for (uint32_t g = 0; g < groups.size(); ++g) {
            seen.Clear();
            walk(groups[g], [&](SigId id) {
                if (!recursive[id] || !seen.Insert(id)) return false;
                if (const uint32_t read = group_of(id); read != None) reads[g].push_back(read);
                return true;
            });
        }
        const Components order(reads);

        // Give each node the last component it depends on.
        std::vector<uint32_t> last(S.Size(), None);
        const auto later = [](uint32_t a, uint32_t b) { return a == None ? b : b == None ? a : std::max(a, b); };
        for (const SigId id : nodes) {
            if (const uint32_t g = group_of(id); g != None) last[id] = order.Of[g];
            else if (S.KindOf(id) != SigKind::Proj && S.KindOf(id) != SigKind::Rec)
                for (const SigId c : S.Children(id)) last[id] = later(last[id], last[c]);
        }
        std::vector<Component> components(order.Members.size());
        IdSet inner(S.Size());
        for (uint32_t c = 0; c < components.size(); ++c) {
            components[c].Row = Rows.size();
            for (const uint32_t g : order.Members[c]) {
                FirstRow[groups[g]] = uint32_t(Rows.size());
                Rows.resize(Rows.size() + S.Get(groups[g]).ChildCount);
                components[c].Branches.append_range(S.Children(groups[g]));
                walk(groups[g], [&](SigId id) { return last[id] == c && inner.Insert(id); });
            }
        }
        for (const SigId id : nodes) {
            if (S.KindOf(id) == SigKind::Rec) continue;
            if (last[id] == None) Val[id] = Eval(id);
            else (inner.contains(id) ? components[last[id]].Inner : components[last[id]].Readers).push_back(id);
        }
        for (const Component &c : components) Solve(c);
    }
};

} // namespace

template<class T> std::vector<SigId> Types::Table<T>::Extend(const Signals &s, std::span<const SigId> roots) {
    enum : uint8_t { No, Yes, New };
    Of.resize(s.Size());
    Known.resize(s.Size(), No);
    std::vector<SigId> stack(roots.begin(), roots.end());
    SigId first = SigId(s.Size());
    size_t count = 0;
    Walk(s, stack, [&](SigId id) {
        if (Known[id] != No) return false;
        Known[id] = New;
        first = std::min(first, id);
        ++count;
        return true;
    });
    std::vector<SigId> found;
    found.reserve(count);
    for (SigId id = first; found.size() < count; ++id)
        if (Known[id] == New) {
            Known[id] = Yes;
            found.push_back(id);
        }
    return found;
}

const std::vector<Nature> &Types::Natures(std::span<const SigId> roots) {
    Settle(S, NatureTable.Extend(S, roots), NatureTable.Of, NatureOf);
    return NatureTable.Of;
}

const std::vector<Variability> &Types::Variabilities(std::span<const SigId> roots) {
    Settle(S, VariabilityTable.Extend(S, roots), VariabilityTable.Of, VariabilityOf);
    return VariabilityTable.Of;
}

const std::vector<Interval> &Types::Intervals(std::span<const SigId> roots) {
    const std::vector<SigId> nodes = IntervalTable.Extend(S, roots);
    std::vector<Interval> &of = IntervalTable.Of;
    Bounds.resize(S.Size());
    FirstRow.resize(S.Size());
    IntervalSolver{S, Bounds, Rows, FirstRow}.Infer(nodes);
    for (const SigId id : nodes)
        if (S.KindOf(id) != SigKind::Rec) of[id] = Hull(Bounds[id]);
    for (const SigId id : nodes) {
        if (S.KindOf(id) != SigKind::Rec) continue;
        of[id] = Interval::Empty();
        for (const SigId branch : S.Children(id)) of[id] = Reunion(of[id], of[branch]);
    }
    return of;
}

} // namespace faustlens
