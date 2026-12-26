// Run simplification after promotion to preserve literal nature.
#pragma once

#include "signal/Signal.h"
#include "signal/Type.h"

#include <initializer_list>
#include <span>
#include <string_view>
#include <vector>

namespace faustlens {

// Return the rewritten node id.
SigId SimpBinOp(Signals &, BinOpCode, SigId, SigId);
// Fold constants and apply only the rules valid for every binary operator.
SigId FoldBinOp(Signals &, BinOpCode, SigId, SigId);
SigId SimpIntCast(Signals &, SigId);
SigId SimpFloatCast(Signals &, SigId);
SigId SimpSelect2(Signals &, SigId sel, SigId a, SigId b);
SigId SimpControl(Signals &, SigId, SigId cond);

// Simplify constant and nested delays while preserving current-sample projections.
SigId SimpDelay(Signals &, SigId, SigId delay);
SigId SimpDelay1(Signals &, SigId);

SigId SimpExtended(Signals &, Ext, std::span<const SigId> args);
inline SigId SimpExtended(Signals &s, Ext e, std::initializer_list<SigId> args) {
    return SimpExtended(s, e, std::span<const SigId>(args.begin(), args.size()));
}

bool IsNum(const Signals &, SigId);
bool IsBinOp(const Signals &, SigId, BinOpCode);

inline double NumOf(const Signals &s, SigId id) { return s.KindOf(id) == SigKind::Int ? double(s.IntValue(id)) : s.RealValue(id); }
inline bool IsZeroNum(const Signals &s, SigId id) { return IsNum(s, id) && NumOf(s, id) == 0; }
inline bool IsOneNum(const Signals &s, SigId id) { return IsNum(s, id) && NumOf(s, id) == 1; }
inline bool IsMinusOne(const Signals &s, SigId id) { return IsNum(s, id) && NumOf(s, id) == -1; }

// Name of the operator of a node in Signals::DivisionsByZero.
std::string_view DivisionName(const Signals &, SigId);

// Simplify one signal as the reference does when it evaluates a constant: no promotion, and lowest and highest become their interval bounds.
SigId SimplifyConstant(Signals &, SigId, bool add_normal_form);

// Apply optional additive normalization to unchanged binary nodes; always normalize pow.
std::vector<SigId> Simplify(Signals &, std::span<const SigId> roots, bool add_normal_form);

// Normalize recursive groups, promote, simplify, promote, then clamp table accesses.
std::vector<SigId> Normalize(Signals &, Types &, std::span<const SigId> roots, bool add_normal_form);

// Replace each value whose interval is a single point by that constant, unless its subtree contains an attach or a bargraph.
// Run on a normalized graph before lowering. A control with one possible value is removed from the graph.
// Nodes without a single-valued descendant have unchanged ids. memo maps each rebuilt node to its replacement,
// so later calls over the same arena rebuild shared nodes identically.
std::vector<SigId> PropagateConstants(Signals &, Types &, std::span<const SigId> roots, FlatMap<SigId, SigId> &memo);

} // namespace faustlens
