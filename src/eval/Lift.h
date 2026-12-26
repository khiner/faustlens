// Write a circuit as the term that evaluates to it.
#pragma once

#include "circuit/Circuit.h"
#include "syntax/Term.h"

#include <span>

namespace faustlens {

struct SlotName {
    uint32_t Slot;
    StrId Name;
};

struct Lifted {
    ValueId Term = NoTerm;
    const char *Declined = nullptr;
    CircuitId At = NoCircuit;

    explicit operator bool() const { return Term != NoTerm; }
};

// Free slots require visible source binder names.
Lifted Lift(Terms &, const Circuits &, CircuitId, std::span<const SlotName> ambient = {});

} // namespace faustlens
