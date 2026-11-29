#include "signal/Type.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <utility>

namespace faustlens {

std::vector<Variability> InferVariability(const Signals &s) {
    std::vector<Variability> var(s.Size(), Variability::Konst);

    const auto kid = [&](SigId id, uint32_t i) { return var[s.Child(id, i)]; };
    const auto all = [&](SigId id) {
        Variability v = Variability::Konst;
        for (const SigId c : s.Children(id)) v = Join(v, var[c]);
        return v;
    };

    bool changed = true;
    while (changed) {
        changed = false;
        for (SigId id = 0; id < s.Size(); ++id) {
            const SigNode &n = s.Get(id);
            const Variability was = var[id];
            Variability now = was;
            switch (s.KindOf(id)) {
                case SigKind::Int:
                case SigKind::Real: now = Variability::Konst; break;
                case SigKind::Waveform: now = Variability::Samp; break;
                case SigKind::Input: now = Variability::Samp; break;

                // Delays force sample rate independently of the index expression.
                case SigKind::Delay1:
                case SigKind::Delay:
                case SigKind::Prefix: now = Variability::Samp; break;

                case SigKind::BinOp: now = Join(kid(id, 0), kid(id, 1)); break;
                case SigKind::IntCast:
                case SigKind::BitCast:
                case SigKind::FloatCast: now = kid(id, 0); break;

                case SigKind::Select2:
                case SigKind::Select3: now = all(id); break;

                case SigKind::Attach:
                case SigKind::Control:
                case SigKind::Enable: now = kid(id, 0); break;

                case SigKind::WRTbl: now = n.ChildCount == 4 ? Join(kid(id, 2), kid(id, 3)) : Variability::Konst; break;
                case SigKind::RDTbl: now = Join(kid(id, 0), kid(id, 1)); break;
                case SigKind::Gen: now = kid(id, 0); break;

                case SigKind::Button:
                case SigKind::Checkbox:
                case SigKind::VSlider:
                case SigKind::HSlider:
                case SigKind::NumEntry: now = Variability::Block; break;
                // Meter the third child at block rate or faster.
                case SigKind::VBargraph:
                case SigKind::HBargraph: now = Join(kid(id, 2), Variability::Block); break;

                case SigKind::Soundfile: now = Variability::Block; break;
                case SigKind::SoundfileLength:
                case SigKind::SoundfileRate: now = Join(kid(id, 1), Variability::Block); break;
                case SigKind::SoundfileBuffer: now = Variability::Samp; break;

                // Assume nullary foreign functions vary per sample, as rand does.
                case SigKind::FFun: now = n.ChildCount == 0 ? Variability::Samp : all(id); break;
                case SigKind::FConst: now = Variability::Konst; break;
                case SigKind::FVar: now = Variability::Block; break;

                case SigKind::Rec: now = all(id); break;
                case SigKind::Proj: now = var[s.Child(id, 0)]; break;

                case SigKind::Extended: {
                    switch (Ext(n.Form)) {
                        case Ext::AssertBounds: now = kid(id, 2); break;
                        // Bounds are compile-time constants.
                        case Ext::Lowest:
                        case Ext::Highest: now = Variability::Konst; break;
                        default: now = all(id); break;
                    }
                    break;
                }

                // Use sample rate for error nodes to preserve downstream scheduling.
                case SigKind::Error: now = Variability::Samp; break;
                default: break;
            }
            if (now != was) {
                var[id] = now;
                changed = true;
            }
        }
    }
    return var;
}

namespace {

const Interval Top{};
constexpr double Inf = HUGE_VAL;

// Bounds describe exact arithmetic over this many samples, after which an int32 counter has wrapped.
constexpr double Horizon = 2147483648.0;

// Bounds affine in time: lo(t) = A0 + A1*t and hi(t) = B0 + B1*t for t in [0, Horizon].
// With a rate, an accumulator's bound reaches a fixed point instead of widening to infinity.
struct Aff {
    double A0 = std::numeric_limits<double>::quiet_NaN(), A1 = 0;
    double B0 = std::numeric_limits<double>::quiet_NaN(), B1 = 0;
    int Lsb = 0;

    bool IsEmpty() const { return std::isnan(A0) || std::isnan(B0); }
    bool IsConst() const { return A1 == 0 && B1 == 0; }
    double Lo(double t) const { return A1 == 0 ? A0 : A0 + A1 * t; }
    double Hi(double t) const { return B1 == 0 ? B0 : B0 + B1 * t; }
};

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

// Match the saturating intCast around shifts and bitwise operators.
Aff Arithmetic(BinOpCode b, const Aff &x, const Aff &y) {
    const auto cast = [](Interval (*f)(const Interval &, const Interval &)) {
        return [f](const Interval &a, const Interval &c) { return ivl::IntCast(f(a, c)); };
    };
    switch (b) {
        case BinOpCode::Add: return Add(x, y);
        case BinOpCode::Sub: return Sub(x, y);
        case BinOpCode::Mul: return MulDiv(x, y, false);
        case BinOpCode::Div: return MulDiv(x, y, true);
        case BinOpCode::Rem: return Collapse(ivl::Mod, x, y);
        case BinOpCode::LeftShift: return Collapse(cast(ivl::Lsh), x, y);
        case BinOpCode::RightShift: return Collapse(cast(ivl::ARsh), x, y);
        case BinOpCode::LRightShift: return Collapse(cast(ivl::LRsh), x, y);
        case BinOpCode::GT: return Collapse(ivl::Gt, x, y);
        case BinOpCode::LT: return Collapse(ivl::Lt, x, y);
        case BinOpCode::GE: return Collapse(ivl::Ge, x, y);
        case BinOpCode::LE: return Collapse(ivl::Le, x, y);
        case BinOpCode::EQ: return Collapse(ivl::Eq, x, y);
        case BinOpCode::NE: return Collapse(ivl::Ne, x, y);
        case BinOpCode::AND: return Collapse(cast(ivl::And), x, y);
        case BinOpCode::OR: return Collapse(cast(ivl::Or), x, y);
        case BinOpCode::XOR: return Collapse(cast(ivl::Xor), x, y);
        default: return Lift(Top);
    }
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

// Solve recursive groups one strongly connected component at a time, dependencies first.
struct IntervalSolver {
    const Signals &S;
    std::vector<Aff> Val;
    // One bound per branch of each recursive group, indexed by group id.
    std::vector<std::vector<Aff>> Rows;
    // Certified descending-probe bounds serve as widening thresholds.
    std::vector<std::vector<std::pair<Aff, bool>>> Probes;

    explicit IntervalSolver(const Signals &s) : S(s), Val(s.Size()), Rows(s.Size()), Probes(s.Size()) {}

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
        const SigNode &n = S.Get(id);
        const auto k = [&](uint32_t i) -> const Aff & { return Val[S.Child(id, i)]; };
        switch (S.KindOf(id)) {
            case SigKind::Int: return Lift(ivl::IntNum(S.IntValue(id)));
            case SigKind::Real: return Lift(ivl::RealNum(S.RealValue(id)));
            case SigKind::Waveform: {
                Aff r;
                for (const double v : S.WaveformAt(n.Aux)) r = Join(r, Lift(n.Form == 0 ? ivl::IntNum(int64_t(v)) : ivl::RealNum(v)));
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
            // A reinterpreted encoding is unrelated to the numeric range of its source.
            case SigKind::BitCast: return k(0).IsEmpty() ? Aff{} : Lift(Interval{-9223372036854775808.0, 9223372036854775807.0, 0});

            // Merge branch intervals independently of the selector.
            case SigKind::Select2: return Join(k(1), k(2));
            case SigKind::Select3: return Join(Join(k(1), k(2)), k(3));

            case SigKind::Attach:
            case SigKind::Control:
            case SigKind::Enable:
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
                const std::vector<Aff> &row = Rows[S.Child(id, 0)];
                return n.Payload < row.size() ? row[n.Payload] : Lift(Top);
            }
            default: return Lift(Top);
        }
    }

    // Recompute the nodes that read the component, then return each member's branch bounds.
    std::vector<std::vector<Aff>> Step(std::span<const SigId> members, std::span<const SigId> moving) {
        for (const SigId id : moving) Val[id] = Eval(id);
        std::vector<std::vector<Aff>> fresh;
        for (const SigId g : members) {
            fresh.emplace_back();
            for (const SigId branch : S.Children(g)) fresh.back().push_back(Val[branch]);
        }
        return fresh;
    }

    // Replace the rows by one round of evaluation and report whether every bound stayed or shrank.
    bool Round(std::span<const SigId> members, std::span<const SigId> moving, bool widen) {
        std::vector<std::vector<Aff>> fresh = Step(members, moving);
        bool done = true;
        for (size_t m = 0; m < members.size(); ++m) {
            std::vector<Aff> &row = Rows[members[m]];
            for (size_t b = 0; b < row.size(); ++b) {
                if (widen) fresh[m][b] = WidenBranch(members[m], b, row[b], fresh[m][b]);
                if (!LessEq(fresh[m][b], row[b])) done = false;
            }
            row = std::move(fresh[m]);
        }
        return done;
    }

    Aff WidenBranch(SigId group, size_t branch, const Aff &old, const Aff &fresh) const {
        if (old.IsEmpty() || fresh.IsEmpty()) return fresh;
        const bool lo = fresh.Lo(0) < old.Lo(0) || fresh.Lo(Horizon) < old.Lo(Horizon);
        const bool hi = fresh.Hi(0) > old.Hi(0) || fresh.Hi(Horizon) > old.Hi(Horizon);
        if (!lo && !hi) return fresh;
        const auto &[probe, certified] = Probes[group][branch];
        if (certified && fresh.IsConst() && old.IsConst() && !probe.IsEmpty() && probe.IsConst()) {
            const Interval f = Hull(fresh);
            if (probe.A0 <= f.Lo && f.Hi <= probe.B0) {
                Aff r = fresh;
                if (lo) r.A0 = probe.A0;
                if (hi) r.B0 = probe.B0;
                r.Lsb = std::min(fresh.Lsb, probe.Lsb);
                return r;
            }
        }
        return Widen(old, fresh, lo, hi);
    }

    // Test whether a positive, then a symmetric, seed is a post-fixed point, and tighten a certified one.
    void Probe(std::span<const SigId> members, std::span<const SigId> moving) {
        constexpr double Big = 1073741824.0;
        bool certified = false;
        for (const Interval &seed : {Interval{0, Big, 0}, Interval{-Big, Big, 0}}) {
            for (const SigId g : members) Rows[g].assign(S.Get(g).ChildCount, Lift(seed));
            std::vector<std::vector<Aff>> fresh = Step(members, moving);
            certified = true;
            for (size_t m = 0; m < members.size(); ++m) {
                for (const Aff &v : fresh[m]) certified = certified && LessEq(v, Lift(seed));
                Rows[members[m]] = std::move(fresh[m]);
            }
            if (certified) break;
        }
        if (certified)
            for (int narrow = 0; narrow < MaxNarrowing && !Round(members, moving, false); ++narrow) {}
        for (const SigId g : members) {
            Probes[g].clear();
            for (const Aff &v : Rows[g]) Probes[g].emplace_back(v, certified);
        }
    }

    void Solve(std::span<const SigId> members, std::span<const SigId> moving) {
        Probe(members, moving);
        for (const SigId g : members) Rows[g].assign(S.Get(g).ChildCount, Aff{});
        bool done = false;
        for (int iteration = 1; !done && iteration <= MaxIterations; ++iteration) done = Round(members, moving, iteration > WidenAfter);
        if (!done) {
            for (const SigId g : members) Rows[g].assign(S.Get(g).ChildCount, Lift(Interval{-Inf, Inf}));
        } else {
            for (int narrow = 0; narrow < MaxNarrowing && !Round(members, moving, false); ++narrow) {}
        }
        // Evaluate every reader against the final rows.
        for (const SigId id : moving) Val[id] = Eval(id);
    }

    static constexpr int WidenAfter = 8, MaxNarrowing = 3, MaxIterations = 1000;
};

// Order recursive groups into strongly connected components, dependencies first.
struct Components {
    std::vector<std::vector<SigId>> Members;
    // The highest component each node reads, or -1.
    std::vector<int32_t> Level;

    explicit Components(const Signals &s) : Level(s.Size(), -1) {
        const SigId n = s.Size();
        std::vector<uint8_t> reads(n, 0);
        std::vector<SigId> groups;
        for (SigId id = 0; id < n; ++id) {
            if (s.KindOf(id) == SigKind::Rec) {
                if (s.Get(id).ChildCount != 0) groups.push_back(id);
            } else if (s.KindOf(id) == SigKind::Proj) {
                reads[id] = 1;
            } else {
                for (const SigId c : s.Children(id)) reads[id] |= reads[c];
            }
        }

        // Each group depends on the groups whose projections its branches reach.
        std::vector<std::vector<SigId>> deps(n);
        std::vector<SigId> stamp(n, NoSig), stack;
        for (const SigId g : groups) {
            stack.assign(s.Children(g).begin(), s.Children(g).end());
            while (!stack.empty()) {
                const SigId id = stack.back();
                stack.pop_back();
                if (!reads[id] || stamp[id] == g) continue;
                stamp[id] = g;
                if (s.KindOf(id) == SigKind::Proj) {
                    const SigId target = s.Child(id, 0);
                    if (s.KindOf(target) == SigKind::Rec && s.Get(target).ChildCount != 0) deps[g].push_back(target);
                } else {
                    for (const SigId c : s.Children(id)) stack.push_back(c);
                }
            }
        }

        // Tarjan's algorithm emits a component after every component it depends on.
        std::vector<int32_t> index(n, -1), low(n, 0), component(n, -1);
        std::vector<uint8_t> on_stack(n, 0);
        std::vector<SigId> open;
        struct Frame {
            SigId Group;
            size_t Next;
        };
        std::vector<Frame> frames;
        int32_t counter = 0;
        for (const SigId root : groups) {
            if (index[root] >= 0) continue;
            frames.push_back({root, 0});
            while (!frames.empty()) {
                const SigId g = frames.back().Group;
                if (frames.back().Next == 0) {
                    index[g] = low[g] = counter++;
                    open.push_back(g);
                    on_stack[g] = 1;
                }
                if (frames.back().Next < deps[g].size()) {
                    const SigId d = deps[g][frames.back().Next++];
                    if (index[d] < 0) frames.push_back({d, 0});
                    else if (on_stack[d]) low[g] = std::min(low[g], index[d]);
                    continue;
                }
                if (low[g] == index[g]) {
                    Members.emplace_back();
                    SigId m;
                    do {
                        m = open.back();
                        open.pop_back();
                        on_stack[m] = 0;
                        component[m] = int32_t(Members.size() - 1);
                        Members.back().push_back(m);
                    } while (m != g);
                }
                frames.pop_back();
                if (!frames.empty()) low[frames.back().Group] = std::min(low[frames.back().Group], low[g]);
            }
        }

        for (SigId id = 0; id < n; ++id) {
            if (s.KindOf(id) == SigKind::Rec) continue;
            if (s.KindOf(id) == SigKind::Proj) {
                Level[id] = component[s.Child(id, 0)];
            } else {
                for (const SigId c : s.Children(id)) Level[id] = std::max(Level[id], Level[c]);
            }
        }
    }
};

} // namespace

std::vector<Interval> InferIntervals(const Signals &s) {
    const Components components(s);
    std::vector<std::vector<SigId>> moving(components.Members.size());
    IntervalSolver solver(s);
    for (SigId id = 0; id < s.Size(); ++id) {
        if (s.KindOf(id) == SigKind::Rec) continue;
        if (components.Level[id] < 0) solver.Val[id] = solver.Eval(id);
        else moving[size_t(components.Level[id])].push_back(id);
    }
    for (size_t c = 0; c < components.Members.size(); ++c) solver.Solve(components.Members[c], moving[c]);

    std::vector<Interval> iv(s.Size(), Top);
    for (SigId id = 0; id < s.Size(); ++id) {
        if (s.KindOf(id) != SigKind::Rec) {
            iv[id] = Hull(solver.Val[id]);
        } else if (s.Get(id).ChildCount != 0) {
            Interval merged = Interval::Empty();
            for (const SigId branch : s.Children(id)) merged = Reunion(merged, Hull(solver.Val[branch]));
            iv[id] = merged;
        }
    }
    return iv;
}

} // namespace faustlens
