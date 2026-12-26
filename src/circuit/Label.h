#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace faustlens {

// One step of a label path: a group, or the label's own name at the end.
struct PathSeg {
    std::string Name;
    uint8_t Group = 0; // of a group: 0 `v`, 1 `h`, 2 `t`
};

// Follow a label from the groups around it: `/` returns to the root, `../` leaves a group, and `h:name/` enters one.
// The last segment is the label's own name, which is empty after a trailing group.
void Follow(std::vector<PathSeg> &path, std::string_view label);

// Return the slash-separated path in reference .sig order, innermost first.
std::string PathText(std::span<const PathSeg>);

// Parse backslash escapes and nested brackets; trim key, value, and label whitespace.
void ExtractMetadata(std::string_view full, std::string &label, std::map<std::string, std::set<std::string>> &meta);

std::string LabelOnly(std::string_view full);

} // namespace faustlens
