#include "signal/NormalForm.h"

#include "signal/Simplify.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>
#include <vector>

namespace faustlens {
namespace {

bool IsGEZero(const Signals &s, SigId a) { return IsNum(s, a) && NumOf(s, a) >= 0; }

// Compare absolute values across int and real nature.
bool SameMagnitude(const Signals &s, SigId a, SigId b) {
    if (!IsNum(s, a) || !IsNum(s, b)) return false;
    return std::fabs(NumOf(s, a)) == std::fabs(NumOf(s, b));
}

SigId AddNums(Signals &s, SigId a, SigId b) { return SimpBinOp(s, BinOpCode::Add, a, b); }
SigId SubNums(Signals &s, SigId a, SigId b) { return SimpBinOp(s, BinOpCode::Sub, a, b); }
SigId MulNums(Signals &s, SigId a, SigId b) { return SimpBinOp(s, BinOpCode::Mul, a, b); }
SigId DivNums(Signals &s, SigId a, SigId b) { return SimpBinOp(s, BinOpCode::Div, a, b); }
SigId MinusNum(Signals &s, SigId a) { return MulNums(s, s.MakeInt(-1), a); }

SigId Mul(Signals &s, SigId x, SigId y) { return s.MakeBin(BinOpCode::Mul, x, y); }
SigId Div(Signals &s, SigId x, SigId y) { return s.MakeBin(BinOpCode::Div, x, y); }
SigId Add(Signals &s, SigId x, SigId y) { return s.MakeBin(BinOpCode::Add, x, y); }
SigId Sub(Signals &s, SigId x, SigId y) { return s.MakeBin(BinOpCode::Sub, x, y); }

SigId Pow(Signals &s, SigId x, int32_t n) { return s.Make(SigKind::Extended, uint8_t(Ext::Pow), 0, 0, {x, s.MakeInt(n)}); }
bool IsPow(const Signals &s, SigId t, SigId &x, int32_t &n) {
    if (s.KindOf(t) != SigKind::Extended) return false;
    if (Ext(s.Get(t).Form) != Ext::Pow || s.Get(t).ChildCount != 2) return false;
    if (!s.IsInt(s.Child(t, 1))) return false;
    x = s.Child(t, 0);
    n = s.IntValue(s.Child(t, 1));
    return true;
}

// Store k*x^n*y^m with factors ordered by SigId.
struct MTerm {
    Signals *Sigs;
    SigId Coef;
    std::vector<std::pair<SigId, int>> Factors; // factors and exponents, by ascending id

    MTerm(Signals &s, int32_t k) : Sigs(&s), Coef(s.MakeInt(k)) {}
    static MTerm Of(Signals &s, SigId t) {
        MTerm m(s, 1);
        m.Scale(t, 1);
        return m;
    }

    int Exponent(SigId f) const {
        const auto it = std::ranges::lower_bound(Factors, f, {}, &std::pair<SigId, int>::first);
        return it != Factors.end() && it->first == f ? it->second : 0;
    }
    void Raise(SigId f, int q) {
        const auto it = std::ranges::lower_bound(Factors, f, {}, &std::pair<SigId, int>::first);
        if (it != Factors.end() && it->first == f) it->second += q;
        else Factors.emplace(it, f, q);
    }

    bool IsNotZero() const { return !IsZeroNum(*Sigs, Coef); }
    bool IsNegative() const { return !IsGEZero(*Sigs, Coef); }

    int Complexity() const {
        // Treat coefficients +/-1 as zero cost to terminate sign factoring.
        int c = (IsOneNum(*Sigs, Coef) || IsMinusOne(*Sigs, Coef)) ? 0 : 1;
        for (const auto &[f, q] : Factors) c += (1 + Sigs->Order(f)) * std::abs(q);
        return c;
    }

    // Requires equal signatures.
    void Combine(const MTerm &m, bool negate) {
        if (IsZeroNum(*Sigs, m.Coef)) {
        } else if (IsZeroNum(*Sigs, Coef)) {
            Coef = negate ? MinusNum(*Sigs, m.Coef) : m.Coef;
            Factors = m.Factors;
        } else {
            Coef = negate ? SubNums(*Sigs, Coef, m.Coef) : AddNums(*Sigs, Coef, m.Coef);
        }
        Cleanup();
    }

    void Negate() {
        Coef = MulNums(*Sigs, Coef, Sigs->MakeInt(-1));
        Cleanup();
    }
    void DivBy(const MTerm &m) {
        Coef = DivNums(*Sigs, Coef, m.Coef);
        for (const auto &[f, q] : m.Factors) Raise(f, -q);
        Cleanup();
    }

    // Require every divisor factor with at least its exponent and matching sign.
    bool HasDivisor(const MTerm &n) const {
        if (n.Factors.empty()) return SameMagnitude(*Sigs, Coef, n.Coef);
        return std::ranges::all_of(n.Factors, [&](const auto &factor) { return Exponent(factor.first) / factor.second > 0; });
    }

    static MTerm Gcd(const MTerm &a, const MTerm &b) {
        Signals &s = *a.Sigs;
        MTerm r(s, 1);
        if (SameMagnitude(s, a.Coef, b.Coef)) r.Coef = a.Coef;
        for (const auto &[f, v1] : a.Factors) {
            const int v2 = b.Exponent(f);
            const int c = v1 > 0 && v2 > 0 ? std::min(v1, v2) : v1 < 0 && v2 < 0 ? std::max(v1, v2) : 0;
            if (c != 0) r.Factors.emplace_back(f, c);
        }
        return r;
    }

    // Store one quotient per signal order, with coefficients in order zero.
    // Exclude coefficients from signatures so 2*x and 3*x share an entry.
    SigId Tree(bool signature = false, bool negative = false) const {
        Signals &s = *Sigs;
        if (Factors.empty() || IsZeroNum(s, Coef)) {
            if (signature) return s.MakeInt(1);
            return negative ? MinusNum(s, Coef) : Coef;
        }

        SigId a[4], b[4];
        for (int order = 0; order < 4; ++order) {
            a[order] = b[order] = NoSig;
            for (const auto &[f, q] : Factors) {
                if (q == 0 || std::min(s.Order(f), 3) != order) continue;
                if (q > 0) MulLeft(s, a[order], PowTerm(s, f, q));
                else MulLeft(s, b[order], PowTerm(s, f, -q));
            }
        }

        if (signature) a[0] = NoSig;
        else if (negative) a[0] = IsMinusOne(s, Coef) ? NoSig : MinusNum(s, Coef);
        else if (IsOneNum(s, Coef)) a[0] = NoSig;
        else a[0] = Coef;

        SigId r = NoSig;
        for (int order = 0; order < 4; ++order) {
            if (a[order] != NoSig && b[order] != NoSig) MulLeft(s, r, Div(s, a[order], b[order]));
            else if (a[order] != NoSig) MulLeft(s, r, a[order]);
            else if (b[order] != NoSig) DivLeft(s, r, b[order]);
        }
        return r == NoSig ? s.MakeInt(1) : r;
    }

    void Scale(SigId t, int sign) {
        SigId x;
        int32_t n;
        if (IsNum(*Sigs, t)) {
            Coef = sign > 0 ? MulNums(*Sigs, Coef, t) : DivNums(*Sigs, Coef, t);
        } else if (IsBinOp(*Sigs, t, BinOpCode::Mul)) {
            Scale(Sigs->Child(t, 0), sign);
            Scale(Sigs->Child(t, 1), sign);
        } else if (IsBinOp(*Sigs, t, BinOpCode::Div)) {
            Scale(Sigs->Child(t, 0), sign);
            Scale(Sigs->Child(t, 1), -sign);
        } else if (IsPow(*Sigs, t, x, n)) {
            Raise(x, sign * n);
        } else {
            Raise(t, sign);
        }
    }

    void Cleanup() {
        if (IsZeroNum(*Sigs, Coef)) {
            Factors.clear();
            return;
        }
        std::erase_if(Factors, [](const auto &f) { return f.second == 0; });
    }

    static SigId PowTerm(Signals &s, SigId f, int q) { return q > 1 ? Pow(s, f, q) : f; }
    static void MulLeft(Signals &s, SigId &r, SigId x) { r = r == NoSig ? x : Mul(s, r, x); }
    static void DivLeft(Signals &s, SigId &r, SigId x) { r = Div(s, r == NoSig ? s.MakeReal(1.0) : r, x); }
};

// Order by creation id for deterministic sum association.
SigId SimplifyingAdd(Signals &s, SigId x, SigId y) {
    if (IsNum(s, x) && IsNum(s, y)) return AddNums(s, x, y);
    if (IsZeroNum(s, x)) return y;
    if (IsZeroNum(s, y)) return x;
    return x <= y ? Add(s, x, y) : Add(s, y, x);
}

// A value and whether it is added or subtracted.
struct Signed {
    bool Positive;
    SigId Value;
};

Signed AddSigned(Signals &s, Signed a, Signed b) {
    if (IsZeroNum(s, a.Value)) return b;
    if (IsZeroNum(s, b.Value)) return a;
    if (a.Positive == b.Positive) return {a.Positive, Add(s, a.Value, b.Value)};
    return {true, a.Positive ? Sub(s, a.Value, b.Value) : Sub(s, b.Value, a.Value)};
}

struct ATerm {
    Signals *Sigs;
    std::map<SigId, MTerm> Terms;

    explicit ATerm(Signals &s) : Sigs(&s) {}

    void AddTree(SigId t, bool positive = true) {
        if (IsBinOp(*Sigs, t, BinOpCode::Add)) {
            AddTree(Sigs->Child(t, 0), positive);
            AddTree(Sigs->Child(t, 1), positive);
        } else if (IsBinOp(*Sigs, t, BinOpCode::Sub)) {
            AddTree(Sigs->Child(t, 0), positive);
            AddTree(Sigs->Child(t, 1), !positive);
        } else {
            Combine(MTerm::Of(*Sigs, t), !positive);
        }
    }

    void Combine(const MTerm &m, bool sub) {
        const auto [it, added] = Terms.try_emplace(m.Tree(true), m);
        if (!added) it->second.Combine(m, sub);
        else if (sub) it->second.Negate();
    }

    // Only terms that share a factor or a coefficient have a divisor, so compare those pairs, in term order.
    MTerm GreatestDivisor() const {
        std::vector<const MTerm *> terms;
        std::vector<std::pair<uint64_t, uint32_t>> uses; // factors and coefficients, with the terms that have them
        for (const auto &[sig, t] : Terms) {
            const auto at = uint32_t(terms.size());
            terms.push_back(&t);
            for (const auto &[f, q] : t.Factors) uses.emplace_back(f, at);
            // A coefficient whose bits equal a factor's id only adds a pair to compare.
            if (IsNum(*Sigs, t.Coef) && !IsOneNum(*Sigs, t.Coef) && !IsMinusOne(*Sigs, t.Coef)) uses.emplace_back(BitsOf(std::fabs(NumOf(*Sigs, t.Coef))), at);
        }
        std::ranges::sort(uses);
        std::vector<std::pair<uint32_t, uint32_t>> pairs;
        for (size_t i = 0; i < uses.size(); ++i)
            for (size_t j = i + 1; j < uses.size() && uses[j].first == uses[i].first; ++j) pairs.emplace_back(uses[i].second, uses[j].second);
        std::ranges::sort(pairs);
        pairs.erase(std::ranges::unique(pairs).begin(), pairs.end());

        int best = 0;
        MTerm r(*Sigs, 1);
        for (const auto &[a, b] : pairs) {
            MTerm g = MTerm::Gcd(*terms[a], *terms[b]);
            if (const int c = g.Complexity(); c > best) {
                best = c;
                r = std::move(g);
            }
        }
        return r;
    }

    ATerm Factorize(const MTerm &d) const {
        ATerm a(*Sigs), q(*Sigs);
        for (const auto &[sig, t] : Terms) {
            if (t.HasDivisor(d)) {
                MTerm quot = t;
                quot.DivBy(d);
                q.Combine(quot, false);
            } else {
                a.Combine(t, false);
            }
        }
        a.AddTree(Mul(*Sigs, d.Tree(), q.Tree()));
        return a;
    }

    // Group by signal order to preserve control-rate subexpressions.
    SigId Tree() const {
        Signals &s = *Sigs;
        SigId p[5], n[5];
        for (int order = 0; order < 5; ++order) p[order] = n[order] = s.MakeInt(0);

        for (const auto &[sig, m] : Terms) {
            if (m.IsNegative()) {
                const SigId t = m.Tree(false, true);
                n[s.Order(t)] = SimplifyingAdd(s, n[s.Order(t)], t);
            } else {
                const SigId t = m.Tree();
                p[s.Order(t)] = SimplifyingAdd(s, p[s.Order(t)], t);
            }
        }

        Signed sum{true, SubNums(s, p[0], n[0])};
        for (int order = 3; order > 0; --order) sum = AddSigned(s, {true, p[order]}, AddSigned(s, {false, n[order]}, sum));
        // Terms reading recursive state are added last, as the right operand.
        sum = AddSigned(s, AddSigned(s, sum, {false, n[4]}), {true, p[4]});
        return sum.Positive ? sum.Value : Mul(s, s.MakeInt(-1), sum.Value);
    }
};

} // namespace

SigId NormalizeAddTerm(Signals &s, SigId t) {
    ATerm a(s);
    a.AddTree(t);
    for (MTerm d = a.GreatestDivisor(); d.IsNotZero() && d.Complexity() > 0; d = a.GreatestDivisor()) a = a.Factorize(d);
    return a.Tree();
}

} // namespace faustlens
