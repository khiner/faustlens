// Find which expressions declare a program's controls.
#pragma once

#include "syntax/Term.h"

#include <string>
#include <vector>

namespace faustlens {
struct Graph;

struct ControlOrigin {
    std::string Label; // the control's label path, innermost first as in a Plan
    ValueId Term;

    auto operator<=>(const ControlOrigin &) const = default;
};

// Return every control that the compiled program keeps, with each expression that evaluated to it, in label order.
// Equal terms are one expression, so its places can include some that the program never reached.
std::vector<ControlOrigin> ControlOrigins(const Terms &, const Graph &);

} // namespace faustlens
