#pragma once

#include "signal/Ui.h"

#include <string_view>

namespace faustlens::test {

// Return the first widget with this cleaned leaf label, or null.
inline const UiNode *Widget(const UiNode &tree, std::string_view label) {
    const UiNode *found = nullptr;
    ForEachWidget(tree, [&](const UiNode &n) {
        if (!found && n.Label == label) found = &n;
    });
    return found;
}

} // namespace faustlens::test
