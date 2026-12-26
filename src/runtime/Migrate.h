#pragma once

#include "signal/Plan.h"

#include <cstdint>
#include <span>
#include <vector>

namespace faustlens {

struct Instance;

// A plan and the signals that it was lowered from.
struct Lowered {
    const Plan &Plan;
    const Signals &Sigs;
    std::span<const SigId> Roots;
};

// One new state field and the old field whose history it continues.
struct FieldTransfer {
    uint32_t Old = NoField, New = NoField;
    bool Exact = false; // both hold the same signal
};

struct StateTransfer {
    std::vector<FieldTransfer> Fields;
    uint32_t Fresh = 0; // new fields that start from their initial state
};

// Match delay and scalar state by comparing signals, off the audio thread.
// Signals computed identically match first, and then those in matching positions below the outputs.
StateTransfer MatchState(const Lowered &from, const Lowered &to);
// Copy matched fields without allocating.
void TransferState(const StateTransfer &, const Instance &from, Instance &to);

} // namespace faustlens
