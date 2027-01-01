#pragma once

#include "Arena.h"
#include "syntax/Token.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace faustlens {

using ValueId = uint32_t;
using StrId = uint32_t;
using RefId = uint32_t;

inline constexpr ValueId NoTerm = 0xFFFFFFFFu;
inline constexpr RefId NoRef = 0xFFFFFFFFu;

// Use deque storage so that text stays in place as the pool grows.
struct StringPool {
    std::deque<std::string> Strings;
    HashIndex Index;

    uint32_t Intern(std::string_view s) {
        const uint64_t hash = std::hash<std::string_view>{}(s);
        const uint32_t known = Index.Find(hash, [&](uint32_t i) { return Strings[i] == s; });
        if (known != HashIndex::None) return known;
        const auto id = uint32_t(Strings.size());
        Strings.emplace_back(s);
        Index.Insert(hash, id);
        return id;
    }
    std::string_view At(uint32_t id) const { return Strings[id]; }
};

// Shared parser and printer recursion limit.
inline constexpr uint32_t MaxTermDepth = 2048;

enum class Kind : uint8_t {
    Program,
    Import,
    Declare,
    DeclareDef,
    Definition,
    Clause,
    RecDef,
    MdocBlock,
    MdocProse,
    MdocEquation,
    MdocDiagram,
    MdocMetadata,
    MdocListing,
    MdocNotice,

    Seq,
    Par,
    Split,
    Merge,
    RecComp,
    // BinOp stores its operator token in Payload for RowOf.
    BinOp,
    Delay1,
    NegIdent,
    With,
    LetRec,
    ModifLocalDef,
    Apply,
    Access,
    Lambda,
    Case,
    Rule,
    Modulation,
    Modulator,
    Iterate,
    Inputs,
    Outputs,
    Environment,
    Component,
    Library,
    Waveform,
    Route,
    Hole,

    Int,
    Real,
    Ident,
    Str,
    Prim,
    Button,
    Checkbox,
    NumericWidget,
    Bargraph,
    Group,
    SoundfileBox,
    // Children: return type, 1-4 names, argument types, include file, library file.
    // Form gives the name count.
    FFun,
    FConst,
    FVar,

    Count_
};

std::string_view KindName(Kind);

static_assert(int(Kind::Count_) <= 64);
constexpr uint64_t KindMask(std::initializer_list<Kind> ks) {
    uint64_t m = 0;
    for (const Kind k : ks) m |= uint64_t{1} << int(k);
    return m;
}

enum class MergeSpelling : uint8_t { Colon, Plus }; // `:>` / `+>`
// A Hole is a malformed item, or a missing operand, which is empty.
// An unreadable item holds its text and its parsed expressions. An incomplete item, which is only missing a token or an operand, holds the item's tree.
enum class HoleForm : uint8_t { Unreadable, Incomplete, Missing };
enum class PowSpelling : uint8_t { Caret, Fun }; // `^` / `pow`
enum class IterKind : uint8_t { Seq, Par, Sum, Prod };
enum class WidgetKind : uint8_t { VSlider, HSlider, NEntry };
enum class BargraphKind : uint8_t { VBargraph, HBargraph };
enum class GroupKind : uint8_t { VGroup, HGroup, TGroup };
enum class FType : uint8_t { Int, Float };

// Bits of a listing's form for its attributes, in token order from Tok::LstDependencies.
constexpr uint8_t ListingValue(int attribute) { return uint8_t(1 << attribute); }
constexpr uint8_t ListingSet(int attribute) { return uint8_t(8 << attribute); }

// Precisions that a statement applies to, or none for all.
enum Variant : uint16_t {
    Single = 1,
    Double = 2,
    Quad = 4,
    FixedPoint = 8,
};
constexpr Variant VariantOf(Tok precision) { return Variant(1 << (int(precision) - int(Tok::FloatMode))); }
static_assert(VariantOf(Tok::DoubleMode) == Double && VariantOf(Tok::QuadMode) == Quad && VariantOf(Tok::FixedPointMode) == FixedPoint);

enum class Prim : uint8_t {
    Wire,
    Cut,
    Mem,
    Prefix,
    IntCast,
    FloatCast,
    Add,
    Sub,
    Mul,
    Div,
    Mod,
    FDelay,
    And,
    Or,
    Xor,
    Lsh,
    Rsh,
    Lt,
    Le,
    Gt,
    Ge,
    Eq,
    Ne,
    Attach,
    Enable,
    Control,
    Acos,
    Asin,
    Atan,
    Atan2,
    Cos,
    Sin,
    Tan,
    Exp,
    Log,
    Log10,
    Pow,
    Sqrt,
    Abs,
    Min,
    Max,
    Fmod,
    Remainder,
    Floor,
    Ceil,
    Rint,
    Round,
    RdTable,
    RwTable,
    Select2,
    Select3,
    AssertBounds,
    Lowest,
    Highest,
    Count_
};

std::string_view PrimText(Prim);
Prim PrimForToken(Tok);

// Remove one surrounding quote pair from a String lexeme.
constexpr std::string_view StripQuotes(std::string_view s) {
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') return s.substr(1, s.size() - 2);
    return s;
}

// A place where a label reads a name, as `%name`, `%2name` and `%{name}` do: its bytes, its digits and the name.
struct LabelRead {
    size_t Begin, End;
    std::string_view Width, Name;
    bool Open; // nothing closes its brace
};

// Return the first read of a label at or after an offset, or nothing.
constexpr std::optional<LabelRead> NextRead(std::string_view label, size_t from = 0) {
    constexpr std::string_view Digits = "0123456789", InWord = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_";
    for (size_t at = label.find('%', from); at != label.npos; at = label.find('%', at + 1)) {
        const size_t digits = std::min(label.find_first_not_of(Digits, at + 1), label.size());
        const bool braced = label.substr(digits).starts_with('{');
        const size_t name = digits + braced, end = std::min(label.find_first_not_of(InWord, name), label.size());
        const bool open = braced && !label.substr(end).starts_with('}');
        if (braced || end > name) return LabelRead{at, end + (braced && !open), label.substr(at + 1, digits - at - 1), label.substr(name, end - name), open};
    }
    return std::nullopt;
}

// Interned syntax. Payload is a lexeme, a Prim or Tok code, or 0, and Aux holds the Variants of a statement.
struct Terms : Arena<Terms, Kind, ValueId> {
    StringPool Strings;
    std::vector<uint64_t> Kinds; // per term: the kinds of it and of the terms under it, as a KindMask

    Terms() { InternStr(""); } // Reserve id zero for the empty lexeme.
    void Added(ValueId id) {
        uint64_t kinds = KindMask({KindOf(id)});
        for (const ValueId kid : Children(id)) kinds |= Kinds[kid];
        Kinds.push_back(kinds);
    }
    // Return whether a term is of a kind, or has a term of it under it.
    bool Has(ValueId id, Kind kind) const { return Kinds[id] >> int(kind) & 1; }

    ValueId MakePrim(Prim p) { return MakeLeaf(Kind::Prim, uint32_t(p)); }

    StrId InternStr(std::string_view s) { return Strings.Intern(s); }
    std::string_view Str(StrId id) const { return Strings.At(id); }
    // Requires a kind whose payload is text.
    std::string_view Lexeme(ValueId id) const { return Str(Get(id).Payload); }
};

// Return the parameters of a clause or lambda as a lambda's, or nullopt when one is a pattern or repeats.
std::optional<std::vector<ValueId>> ParamsOf(Terms &, ValueId function);

struct TermRef {
    ValueId ValueId = NoTerm;
    uint32_t SpanBegin = 0, SpanEnd = 0;
    // Span including any grouping parentheses.
    uint32_t OuterBegin = 0, OuterEnd = 0;
    uint32_t FirstChild = 0;
    uint32_t ChildCount = 0;
};

// Per-file refs in preorder, with contiguous children in source order.
struct RefTree {
    std::vector<TermRef> Refs;
    std::vector<RefId> ChildPool;

    RefId Root() const { return Refs.empty() ? NoRef : 0; }
    std::span<const RefId> Children(RefId r) const {
        const TermRef &t = Refs[r];
        return {ChildPool.data() + t.FirstChild, t.ChildCount};
    }
    // Return the refs around a byte, innermost first.
    std::vector<RefId> Chain(uint32_t offset) const;
    // Return the refs from the root down to this one, inclusive.
    std::vector<RefId> PathTo(RefId) const;
};

} // namespace faustlens
