// Rebuild recursive groups from the strongly connected components of their projections.
#pragma once

#include "signal/Signal.h"

#include <span>
#include <vector>

namespace faustlens {

// Replace members that only delay or copy another signal by delayed reads of that signal, then partition
// the remaining definitions into minimal strongly connected groups. Non-recursive definitions become plain expressions,
// unread definitions are removed, and structurally equal groups are one node.
std::vector<SigId> NormalizeRecGroups(Signals &, std::span<const SigId> roots);

} // namespace faustlens
