// Interned circuits: what a program evaluates to, before propagation gives it signals.
// The kinds are the faust::Box expressions that can remain after evaluation, so every circuit has known channel counts.
#pragma once

#include "Arena.h"
#include "syntax/Term.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace faustlens {

using CircuitId = uint32_t;

inline constexpr CircuitId NoCircuit = 0xFFFFFFFFu;

enum class CircuitKind : uint8_t {
    // Numeric literals store values, so equivalent spellings share a circuit.
    Int,
    Real,
    Wire, // `_`
    Cut, // `!`
    Prim,
    FFun, // form: FType, payload: name, aux: signature index
    FConst, // form: FType, payload: name, aux: the include file
    FVar, // form: FType, payload: name, aux: the include file
    Button, // payload: label
    Checkbox, // payload: label
    NumericWidget, // form: WidgetKind, payload: label, children: initial value, min, max, step
    Bargraph, // form: BargraphKind, payload: label, children: min, max
    Soundfile, // payload: label, aux: channels
    Waveform, // children: samples
    Group, // form: GroupKind, payload: label, child: body
    Seq,
    Par,
    Split,
    Merge,
    Rec, // lhs, rhs
    Route, // children: ins, outs, and a nested Par of source and destination channels
    Slot, // the parameter of an unapplied function. payload: name, aux: number
    Symbolic, // children: slot, body
    Count_
};

std::string_view CircuitKindName(CircuitKind);

constexpr bool IsComposition(CircuitKind k) { return k >= CircuitKind::Seq && k <= CircuitKind::Rec; }

// Return the primitive's input count; each primitive has one output.
uint8_t PrimArity(Prim);
// Return whether an operator given one argument takes it as its second input, so that `-(1)` subtracts one.
bool TakesSecond(Prim);

struct Arity {
    int32_t Ins = 0, Outs = 0;
};

// Return the channel counts of a composition, or nothing when its operands do not fit.
std::optional<Arity> Fit(CircuitKind, Arity a, Arity b);

// Visit the wires that `:`, `<:` and `:>` put between outputs and inputs: the shorter side repeats.
template<class Wire> void ForEachWire(size_t outs, size_t ins, Wire wire) {
    for (size_t k = 0; k < std::max(outs, ins); ++k) wire(k % outs, k % ins);
}

struct Signature {
    std::string Args; // one FType per argument, or 2 for `any`
    StrId Include = 0, Library = 0;
    bool operator==(const Signature &) const = default;
};

struct Circuits : Arena<Circuits, CircuitKind, CircuitId> {
    std::vector<Arity> Arities; // by id
    std::vector<Signature> Signatures;
    StringPool Strings; // labels, parameters and foreign names
    // Slot numbers are local to one evaluation; compare circuits from two with a slot bijection.
    uint32_t LastSlot = 0;

    void Added(CircuitId);

    Arity ArityOf(CircuitId c) const { return Arities[c]; }
    bool IsNumber(CircuitId c) const { return KindOf(c) == CircuitKind::Int || KindOf(c) == CircuitKind::Real; }
    double NumberOf(CircuitId c) const { return KindOf(c) == CircuitKind::Int ? IntValue(c) : RealValue(c); }
    // Return the channels that a route joins as source and destination pairs, counted from one.
    std::vector<int32_t> RoutePairs(CircuitId) const;

    CircuitId MakePrim(Prim p) { return MakeLeaf(CircuitKind::Prim, uint32_t(p)); }
    CircuitId NewSlot(std::string_view name) { return MakeLeaf(CircuitKind::Slot, Strings.Intern(name), ++LastSlot); }
    uint32_t AddSignature(Signature);

    std::string_view Str(StrId id) const { return Strings.At(id); }
};

} // namespace faustlens
