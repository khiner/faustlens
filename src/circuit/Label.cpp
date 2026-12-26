#include "circuit/Label.h"

#include <algorithm>
#include <ranges>

namespace faustlens {
namespace {

std::string Strip(const std::string &s) {
    const size_t i = s.find_first_not_of(" \t");
    return i == std::string::npos ? "" : s.substr(i, s.find_last_not_of(" \t") + 1 - i);
}

} // namespace

void Follow(std::vector<PathSeg> &path, std::string_view s) {
    for (;;) {
        if (s.starts_with('/')) {
            path.clear();
            s.remove_prefix(1);
        } else if (s.starts_with("../")) {
            if (!path.empty()) path.pop_back();
            s.remove_prefix(3);
        } else if (s.starts_with("./")) {
            s.remove_prefix(2);
        } else if (s.size() >= 2 && s[1] == ':') {
            const size_t slash = std::min(s.find('/', 2), s.size());
            path.push_back({std::string(s.substr(2, slash - 2)), uint8_t(s.front() == 'h' ? 1 : s.front() == 't' ? 2 : 0)});
            s.remove_prefix(std::min(slash + 1, s.size()));
        } else {
            // Split paths only at group prefixes such as `v:`, preserving slashes in leaf names.
            path.push_back({std::string(s)});
            return;
        }
    }
}

std::string PathText(std::span<const PathSeg> path) {
    std::string out;
    for (const PathSeg &seg : path | std::views::reverse) {
        if (&seg != &path.back()) out += '/';
        out += seg.Name;
    }
    return out;
}

void ExtractMetadata(std::string_view full, std::string &label, std::map<std::string, std::set<std::string>> &meta) {
    std::string plain, key, value;
    std::string *part = &plain;
    int depth = 0; // of brackets
    bool escaped = false;
    for (const char c : full) {
        if (escaped) {
            *part += c;
            escaped = false;
        } else if (c == '\\') {
            escaped = true;
        } else if (c == '[' && depth++ == 0) {
            part = &key;
        } else if (c == ']' && part != &plain && --depth == 0) {
            meta[Strip(key)].insert(Strip(value));
            key.clear();
            value.clear();
            part = &plain;
        } else if (c == ':' && part == &key && depth == 1) {
            // Nested colons belong to the metadata key.
            part = &value;
        } else {
            *part += c;
        }
    }
    label = Strip(plain);
}

std::string LabelOnly(std::string_view full) {
    std::string label;
    std::map<std::string, std::set<std::string>> ignored;
    ExtractMetadata(full, label, ignored);
    return label;
}

} // namespace faustlens
