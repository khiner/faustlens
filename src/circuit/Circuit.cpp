#include "circuit/Circuit.h"

#include <algorithm>
#include <array>

namespace faustlens {
namespace {

// Keep primitive arities in PrimText order, with a trailing zero for Count_.
constexpr std::array<uint8_t, size_t(Prim::Count_) + 1> PrimArities = {
    1, 1, 1, 2, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1,
    1, 2, 1, 1, 1, 1, 1, 1, 2, 1, 1, 2, 2, 2, 2, 1, 1, 1, 1, 3, 5, 3, 4, 3, 1, 1, 0,
};

constexpr std::array<std::string_view, size_t(CircuitKind::Count_)> Names = {
    "Int",       "Real",     "Wire",  "Cut", "Prim", "FFun",  "FConst", "FVar", "Button", "Checkbox", "NumericWidget", "Bargraph",
    "Soundfile", "Waveform", "Group", "Seq", "Par",  "Split", "Merge",  "Rec",  "Route",  "Slot",     "Symbolic",
};

} // namespace

std::string_view CircuitKindName(CircuitKind k) { return Names[size_t(k)]; }

uint8_t PrimArity(Prim p) { return PrimArities[size_t(p)]; }
bool TakesSecond(Prim p) { return (p >= Prim::Add && p <= Prim::Control) || p == Prim::Pow; }

std::optional<Arity> Fit(CircuitKind k, Arity a, Arity b) {
    const auto when = [](bool fits, Arity whole) { return fits ? std::optional(whole) : std::nullopt; };
    switch (k) {
        case CircuitKind::Seq: return when(a.Outs == b.Ins, {a.Ins, b.Outs});
        case CircuitKind::Par: return Arity{a.Ins + b.Ins, a.Outs + b.Outs};
        case CircuitKind::Split: return when(a.Outs != 0 && b.Ins != 0 && b.Ins % a.Outs == 0, {a.Ins, b.Outs});
        case CircuitKind::Merge: return when(a.Outs != 0 && b.Ins != 0 && a.Outs % b.Ins == 0, {a.Ins, b.Outs});
        case CircuitKind::Rec: return when(b.Ins <= a.Outs && b.Outs <= a.Ins, {a.Ins - b.Outs, a.Outs});
        default: return std::nullopt;
    }
}

void Circuits::Added(CircuitId id) {
    const Node &n = Get(id);
    const auto kid = [&](uint32_t i) { return Arities[Child(id, i)]; };
    const auto infer = [&]() -> Arity {
        switch (KindOf(id)) {
            case CircuitKind::Wire:
            case CircuitKind::Bargraph: return {1, 1};
            case CircuitKind::Cut: return {1, 0};
            case CircuitKind::Prim: return {PrimArity(Prim(n.Payload)), 1};
            case CircuitKind::FFun: return {int32_t(Signatures[n.Aux].Args.size()), 1};
            case CircuitKind::Soundfile: return {2, 2 + int32_t(n.Aux)};
            case CircuitKind::Waveform: return {0, 2};
            case CircuitKind::Group: return kid(0);
            case CircuitKind::Seq:
            case CircuitKind::Par:
            case CircuitKind::Split:
            case CircuitKind::Merge:
            case CircuitKind::Rec: return Fit(KindOf(id), kid(0), kid(1)).value();
            case CircuitKind::Route: return {IntValue(Child(id, 0)), IntValue(Child(id, 1))};
            case CircuitKind::Symbolic: return {kid(1).Ins + 1, kid(1).Outs};
            default: return {0, 1};
        }
    };
    Arities.push_back(infer());
}

std::vector<int32_t> Circuits::RoutePairs(CircuitId route) const {
    std::vector<int32_t> pairs;
    CircuitId rest = Child(route, 2);
    for (; KindOf(rest) == CircuitKind::Par; rest = Child(rest, 1)) pairs.push_back(IntValue(Child(rest, 0)));
    pairs.push_back(IntValue(rest));
    return pairs;
}

uint32_t Circuits::AddSignature(Signature s) {
    const auto at = std::ranges::find(Signatures, s);
    if (at != Signatures.end()) return uint32_t(at - Signatures.begin());
    Signatures.push_back(std::move(s));
    return uint32_t(Signatures.size() - 1);
}

} // namespace faustlens
