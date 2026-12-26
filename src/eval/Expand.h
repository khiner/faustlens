#pragma once

#include "syntax/Edit.h"

namespace faustlens {
struct Session;
struct FileView;

// Return one rewrite for preview or materialization, preserving comments when spliced.
// Evaluates only what the selected expression needs, independently of any compile.
Edit Expand(Session &, const FileView &, RefId);

} // namespace faustlens
