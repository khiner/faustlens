#pragma once

#include "signal/Interval.h"
#include "signal/Promote.h"
#include "signal/Signal.h"
#include "signal/Type.h"

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace faustlens {

enum class Band : uint8_t { Init, Control, Sample };

// Return maximum local delays per node, or an error for unbounded indices.
std::expected<std::vector<int32_t>, std::string> MaxDelays(const Signals &, std::span<const Interval>, std::span<const SigId> roots);

// Preserve these layout categories for state migration.
struct DelayLine {
    int32_t MaxDelay = 0;
    uint32_t Extent = 0; // slots, 0 where no array is needed
    bool Ring = false; // indexed through the shared `IOTA` counter
};

DelayLine LineFor(const Signals &, SigId, int32_t max_delay);

} // namespace faustlens
