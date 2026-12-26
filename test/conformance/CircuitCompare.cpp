#include "conformance/CircuitCompare.h"

#include <cmath>
#include <format>
#include <map>
#include <ranges>
#include <set>
#include <span>
#include <tuple>
#include <utility>

namespace faustlens::test {
namespace {

// Return whether the payload is interned text. Slot names are local, so slots are compared through a bijection.
bool Named(CircuitKind k) { return k >= CircuitKind::FFun && k <= CircuitKind::Group && k != CircuitKind::Waveform; }

// Use relative tolerance for the limited precision of reference .box output.
bool Close(double p, double q) { return p == q || std::fabs(p - q) <= 1e-9 * std::max(1.0, std::fabs(p)); }

struct Comparer {
    const Circuits &A;
    const Circuits &B;
    // By node pair and binder depth, because shared subgraphs can be read under different binders.
    std::map<std::tuple<CircuitId, CircuitId, size_t>, bool> Memo;
    // Track enclosing symbolic bindings innermost last.
    std::vector<std::pair<uint32_t, uint32_t>> Binders;
    std::string Why;

    bool Equal(CircuitId x, CircuitId y) {
        const auto [known, added] = Memo.try_emplace({x, y, Binders.size()}, true);
        if (added) known->second = Compare(x, y);
        return known->second;
    }

    bool No(CircuitId x, CircuitId y, std::string reason) {
        if (Why.empty()) Why = std::move(reason) + "\n  left:  " + PrintCircuit(A, x) + "\n  right: " + PrintCircuit(B, y);
        return false;
    }

    bool Compare(CircuitId x, CircuitId y) {
        const Node &nx = A.Get(x), &ny = B.Get(y);
        const CircuitKind kind = A.KindOf(x);
        // Compare flattened chains because the reference printer uses equal precedence for :, <:, and :>.
        if (Chained(kind) || Chained(B.KindOf(y)) || (kind == CircuitKind::Par && B.KindOf(y) == kind)) return SameChain(x, y);
        if (nx.Kind != ny.Kind) return No(x, y, "different kinds");
        if (nx.Form != ny.Form) return No(x, y, "different form tags");
        if (nx.ChildCount != ny.ChildCount) return No(x, y, "different arities");

        if (kind == CircuitKind::Real) return Close(A.RealValue(x), B.RealValue(y)) || No(x, y, "different reals");
        if (kind == CircuitKind::Slot) {
            for (const auto &[l, r] : std::views::reverse(Binders))
                if (l == nx.Aux || r == ny.Aux) return (l == nx.Aux && r == ny.Aux) || No(x, y, "slot mismatch");
            return No(x, y, "a slot with no binder in scope");
        }
        if (kind == CircuitKind::Symbolic) {
            Binders.emplace_back(A.Get(A.Child(x, 0)).Aux, B.Get(B.Child(y, 0)).Aux);
            const bool same = Equal(A.Child(x, 1), B.Child(y, 1));
            Binders.pop_back();
            return same;
        }
        if (Named(kind) ? A.Str(nx.Payload) != B.Str(ny.Payload) : nx.Payload != ny.Payload) return No(x, y, "different labels or values");
        if (kind == CircuitKind::Soundfile && nx.Aux != ny.Aux) return No(x, y, "different channel counts");
        if ((kind == CircuitKind::FConst || kind == CircuitKind::FVar) && A.Str(nx.Aux) != B.Str(ny.Aux)) return No(x, y, "different include files");
        if (kind == CircuitKind::FFun) {
            const Signature &u = A.Signatures[nx.Aux], &v = B.Signatures[ny.Aux];
            if (u.Args != v.Args || A.Str(u.Include) != B.Str(v.Include) || A.Str(u.Library) != B.Str(v.Library))
                return No(x, y, "different foreign signatures");
        }
        for (uint32_t i = 0; i < nx.ChildCount; ++i)
            if (!Equal(A.Child(x, i), B.Child(y, i))) return false;
        return true;
    }

    struct Chain {
        std::vector<CircuitId> Operands;
        std::vector<CircuitKind> Ops;
    };
    bool SameChain(CircuitId x, CircuitId y) {
        Chain cx, cy;
        Flatten(A, x, A.KindOf(x) == CircuitKind::Par, cx);
        Flatten(B, y, B.KindOf(y) == CircuitKind::Par, cy);
        if (cx.Ops != cy.Ops) return No(x, y, std::format("different composition chains ({} vs {})", cx.Ops.size(), cy.Ops.size()));
        for (size_t i = 0; i < cx.Operands.size(); ++i)
            if (!Equal(cx.Operands[i], cy.Operands[i])) return false;
        return true;
    }
    static bool Chained(CircuitKind k) { return k == CircuitKind::Seq || k == CircuitKind::Split || k == CircuitKind::Merge; }
    static void Flatten(const Circuits &s, CircuitId c, bool par, Chain &out) {
        const CircuitKind k = s.KindOf(c);
        if (par ? k != CircuitKind::Par : !Chained(k)) return out.Operands.push_back(c);
        Flatten(s, s.Child(c, 0), par, out);
        out.Ops.push_back(k);
        Flatten(s, s.Child(c, 1), par, out);
    }
};

} // namespace

std::expected<void, std::string> Isomorphic(const Circuits &a, CircuitId x, const Circuits &b, CircuitId y) {
    Comparer c{a, b};
    if (!c.Equal(x, y)) return std::unexpected(std::move(c.Why));
    return {};
}

std::string PrintCircuit(const Circuits &s, CircuitId c, int max_depth) {
    if (c == NoCircuit) return "none";
    const Node &n = s.Get(c);
    const CircuitKind k = s.KindOf(c);
    std::string out(CircuitKindName(k));
    if (k == CircuitKind::Int) out += std::format("({})", s.IntValue(c));
    // Preserve fixed-point formatting in diagnostic snapshots.
    if (k == CircuitKind::Real) out += std::format("({:f})", s.RealValue(c));
    if (k == CircuitKind::Prim) out += std::format("({})", PrimText(Prim(n.Payload)));
    if (Named(k)) out += std::format("({})", s.Str(n.Payload));
    if (k == CircuitKind::Slot) out += std::format("#{}", n.Aux);
    if (n.ChildCount == 0) return out;
    if (max_depth <= 0) return out + "[...]";
    out += "[";
    for (uint32_t i = 0; i < n.ChildCount; ++i) {
        if (i) out += " ";
        out += PrintCircuit(s, s.Child(c, i), max_depth - 1);
    }
    return out + "]";
}

std::map<std::string, std::vector<std::string>> DeclareView(const MetaSet &m) {
    std::map<std::string, std::vector<std::string>> raw;
    std::vector<std::string> order;
    for (const auto &[k, v] : m.Entries) {
        if (raw.find(k) == raw.end()) order.push_back(k);
        raw[k].push_back(v);
    }

    std::map<std::string, std::vector<std::string>> out;
    for (const std::string &k : order) {
        const std::vector<std::string> &vs = raw[k];
        // Preserve repeated author and contributor metadata as the reference printer does.
        if (k == "author") {
            out["author"].push_back(vs.front());
            for (size_t i = 1; i < vs.size(); ++i) out["contributor"].push_back(vs[i]);
            continue;
        }
        if (k == "contributor") {
            for (const std::string &v : vs) out["contributor"].push_back(v);
            continue;
        }
        std::string key = k;
        for (char &c : key)
            if (c == '.' || c == ':' || c == '/') c = '_';
        out[key].push_back(vs.front());
    }
    return out;
}

namespace {

// Exclude reference-generated compilation metadata from comparison.
bool IsSynthesizedKey(const std::string &k) {
    if (k == "version" || k == "compile_options") return true;
    constexpr std::string_view Path = "library_path";
    if (!k.starts_with(Path) || k.size() == Path.size()) return false;
    return k.find_first_not_of("0123456789", Path.size()) == std::string::npos;
}

std::string Join(std::span<const std::string> vs) {
    std::string out;
    for (const std::string &v : vs) out += (out.empty() ? "\"" : "\", \"") + v;
    return out.empty() ? "<none>" : out + "\"";
}

} // namespace

std::expected<void, std::string> SameDeclares(const MetaSet &ours, const MetaSet &theirs) {
    auto a = DeclareView(ours), b = DeclareView(theirs);
    for (auto *m : {&a, &b})
        for (auto it = m->begin(); it != m->end();) it = IsSynthesizedKey(it->first) ? m->erase(it) : std::next(it);

    for (const auto &[k, vs] : a) {
        const auto it = b.find(k);
        if (it == b.end()) return std::unexpected("declare " + k + ": " + Join(vs) + " on our side, absent on theirs");
        if (it->second != vs) return std::unexpected("declare " + k + ": " + Join(vs) + " against " + Join(it->second));
    }
    for (const auto &[k, vs] : b) {
        if (a.contains(k)) continue;
        return std::unexpected("declare " + k + ": absent on our side, " + Join(vs) + " on theirs");
    }
    return {};
}

} // namespace faustlens::test
