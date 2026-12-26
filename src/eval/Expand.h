#pragma once

#include "eval/Eval.h"
#include "syntax/Edit.h"

#include <expected>
#include <string>

namespace faustlens {

// Return the environment that a place in a file is evaluated in, with symbolic parameters.
std::expected<EnvId, const char *> ContextAt(Evaluator &, const ParsedFile &, RefId);

// Return one rewrite of a file for preview or materialization, preserving comments when spliced.
// Evaluates only what the selected expression needs, independently of any compile.
Edit Expand(Session &, const std::string &path, RefId);

} // namespace faustlens
