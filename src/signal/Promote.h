#pragma once

#include "signal/Signal.h"
#include "signal/Type.h"

#include <span>
#include <vector>

namespace faustlens {

// Add implicit cast nodes while preserving the simplification pass order.
std::vector<SigId> Promote(Signals &, Types &, std::span<const SigId> roots);

// Clamp table indices to [0, size-1] unless intervals prove them in range.
std::vector<SigId> ClampTables(Signals &, Types &, std::span<const SigId> roots);

} // namespace faustlens
