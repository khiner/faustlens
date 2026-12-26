// Relate terms to the places in a parsed file that write them.
#pragma once

#include "files/Session.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace faustlens {

struct Span {
    uint32_t Begin = 0, End = 0;
};

// Return every source range for this value.
std::vector<Span> Marks(const ParsedFile &, ValueId);

// Return a byte anchor for this source occurrence.
std::optional<uint32_t> OffsetOfRef(const ParsedFile &, RefId);

} // namespace faustlens
