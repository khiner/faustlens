#pragma once

#include "syntax/Edit.h"
#include "syntax/Printer.h"
#include "syntax/Term.h"
#include "syntax/Token.h"

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace faustlens {

struct Replacement {
    uint32_t Begin = 0, End = 0;
    std::string Text;
};

// Replacements are disjoint and source-ordered; relocated spans are copied.
using EditScript = std::vector<Replacement>;

std::string ApplyScript(std::string_view src, const EditScript &);

// Source context reusable across edits to one parse.
struct SpliceContext {
    const Terms &Terms;
    std::string_view Src;
    const RefTree &Refs;
    const TokenVector &Tokens;
    std::vector<Ctx> Ctxs;
    std::vector<uint32_t> LineStarts;
    std::unordered_map<ValueId, std::vector<RefId>> ByValue;
    // The text between the operands of each infix operator and the arguments of each route, in source order.
    struct Gap {
        uint32_t Begin, End;
        uint32_t Lead; // where the right operand's own comments begin
        ValueId Of;
    };
    std::vector<Gap> Gaps;

    SpliceContext(const faustlens::Terms &, std::string_view src, const RefTree &, const TokenVector &);

    // Return the target's print context with its starting column as indent.
    Ctx At(RefId target) const;

    // Keep replacements within the target outer span.
    EditScript Splice(RefId target, ValueId new_root) const;
    // Use explicit links to retain, relocate, or copy source occurrences.
    // An operator that already follows an operand keeps its text, and a new one is spaced like its neighbours.
    // An edit with a spelling writes that text, in parentheses where the target's place needs them.
    // An extraction also writes its definition: after the last one of its `with`, or in a new `with` after the body of its definition.
    EditScript Splice(const Edit &) const;

    uint32_t LeadOf(const Gap &) const;
    // Return the gap that begins or ends at this offset, or null.
    const Gap *GapFrom(uint32_t begin) const;
    const Gap *GapTo(uint32_t end) const;

    // Return matching refs sorted by OuterBegin, or null.
    const std::vector<RefId> *Claims(ValueId) const;
};

} // namespace faustlens
