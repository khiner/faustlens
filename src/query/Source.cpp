#include "query/Source.h"

#include <algorithm>

namespace faustlens {

std::vector<Span> Marks(const ParsedFile &f, ValueId subject) {
    std::vector<Span> out;
    if (subject == NoTerm) return out;
    for (const TermRef &r : f.Refs.Refs)
        if (r.ValueId == subject) out.push_back({r.SpanBegin, r.SpanEnd});
    return out;
}

std::optional<uint32_t> OffsetOfRef(const ParsedFile &f, RefId i) {
    if (i >= f.Refs.Refs.size()) return std::nullopt;
    const TermRef &r = f.Refs.Refs[i];
    // Return the first byte outside child spans.
    uint32_t at = r.OuterBegin;
    for (const RefId c : f.Refs.Children(i)) {
        const TermRef &kid = f.Refs.Refs[c];
        if (at < kid.OuterBegin) return at;
        at = std::max(at, kid.OuterEnd);
    }
    if (at < r.OuterEnd) return at;
    return r.OuterBegin;
}

} // namespace faustlens
