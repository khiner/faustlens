// Shared operator binding powers for parsing and printing.
#pragma once

#include "syntax/Term.h"
#include "syntax/Token.h"

#include <cstdint>

namespace faustlens {

enum class Assoc : uint8_t { Left, Right };

// Suffix operators take a braced block.
enum class OpShape : uint8_t { Infix, Postfix, Suffix };

struct OpRow {
    uint8_t Level = 0; // 1..15 from lowest precedence; 0 for non-operators
    Assoc Assoc = Assoc::Left;
    OpShape Shape = OpShape::Infix;
    Kind Kind = Kind::Count_;
    bool Spaced = false; // space composition operators
    Tok Tok = Tok::Count_;
};

// Allow equal precedence on the associative side.
constexpr uint16_t LeftBp(const OpRow &r) { return uint16_t(2 * r.Level + (r.Assoc == Assoc::Right ? 1 : 0)); }
constexpr uint16_t RightBp(const OpRow &r) { return uint16_t(2 * r.Level + (r.Assoc == Assoc::Left ? 1 : 0)); }

// Read the operator from BinOp payloads.
const OpRow &RowOf(Tok);
const OpRow &RowOf(Kind);
const OpRow &RowOf(const Terms &, ValueId);

enum class Level : uint8_t { Expression, Argument };

// Argument positions exclude comma, with, and letrec.
constexpr bool Fits(const OpRow &r, Level level) {
    return level == Level::Expression || (r.Kind != Kind::Par && r.Kind != Kind::With && r.Kind != Kind::LetRec);
}

// An expression written `keyword(name, arguments...)`.
struct CallRow {
    Kind Kind = Kind::Count_;
    Tok First = Tok::Count_; // Later forms have the tokens after it.
    uint8_t Forms = 0, Args = 0;
    Tok Name = Tok::String;
    Level Last = Level::Argument;

    Level LevelOf(size_t arg) const { return arg + 1 == Args ? Last : Level::Argument; }
};

// Return the row of a keyword or kind, or null.
const CallRow *CallOf(Tok);
const CallRow *CallOf(Kind);

} // namespace faustlens
