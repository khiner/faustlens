#pragma once

#include "Arena.h"
#include "syntax/Term.h"

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace faustlens {

using SigId = uint32_t;
inline constexpr SigId NoSig = 0xFFFFFFFFu;

enum class SigKind : uint8_t {
    Int,
    Real,
    Waveform, // form: 1 if not every element is integral. aux: waveform table index
    FConst, // payload: name. form: FType
    FVar, // payload: name. form: FType
    Input, // payload: channel index

    BinOp, // form: `BinOpCode`

    Delay1,
    Delay, // x, n
    Prefix, // Optional state tag: aux=1, payload=original state SigId.

    IntCast,
    FloatCast,
    Select2, // selector, then the two branches

    WRTbl, // size, generator [, write index, write signal]; optional state tag as for Prefix
    RDTbl, // table, index
    Gen,

    // Payload stores the full interned label path.
    Button,
    Checkbox,
    VSlider,
    HSlider,
    NumEntry,
    VBargraph,
    HBargraph,

    Soundfile, // payload: label path. aux: channel count
    SoundfileLength, // soundfile, part
    SoundfileRate, // soundfile, part
    SoundfileBuffer, // soundfile, channel, part, index

    FFun, // payload: name. form: FType. aux: interned argument types, one character each as in Signature
    Attach,
    Control, // x, condition

    // Rec stores branch ids; Proj reads branch Payload.
    Rec,
    Proj,

    Extended, // form: `Ext`

    Count_
};

std::string_view SigKindName(SigKind);

// Preserve reference gBinOpTable order for .sig comparison.
enum class BinOpCode : uint8_t { Add, Sub, Mul, Div, Rem, LeftShift, RightShift, LRightShift, GT, LT, GE, LE, EQ, NE, AND, OR, XOR, Count_ };

std::string_view BinOpName(BinOpCode);

constexpr bool IsComparison(BinOpCode b) { return b >= BinOpCode::GT && b <= BinOpCode::NE; }
constexpr bool IsBitwise(BinOpCode b) { return (b >= BinOpCode::LeftShift && b <= BinOpCode::LRightShift) || (b >= BinOpCode::AND && b <= BinOpCode::XOR); }

constexpr bool IsControl(SigKind k) { return k >= SigKind::Button && k <= SigKind::NumEntry; }
constexpr bool IsBargraph(SigKind k) { return k == SigKind::VBargraph || k == SigKind::HBargraph; }
constexpr bool IsWidget(SigKind k) { return IsControl(k) || IsBargraph(k); }
constexpr bool IsLabelled(SigKind k) { return IsWidget(k) || k == SigKind::Soundfile; }

enum class Ext : uint8_t {
    Abs,
    Acos,
    Acosh,
    Asin,
    Asinh,
    Atan,
    Atan2,
    Atanh,
    Ceil,
    Cos,
    Cosh,
    Exp,
    Floor,
    Fmod,
    Log,
    Log10,
    Max,
    Min,
    Pow,
    Remainder,
    Rint,
    Round,
    Sin,
    Sinh,
    Sqrt,
    Tan,
    Tanh,
    AssertBounds,
    Lowest,
    Highest,
    Count_
};

std::string_view ExtName(Ext);

// Builtin foreign math bindings use real unary signatures and the corresponding intrinsic semantics.
inline constexpr Ext BuiltinMath[]{Ext::Acosh, Ext::Asinh, Ext::Atanh, Ext::Cosh, Ext::Sinh, Ext::Tanh};
enum class MathBindings { LateBound, Builtin };
static_assert(uint8_t(Ext::Count_) <= 64);

// Prefix/WRTbl state tags keep histories distinct when transformed values coincide.
// They affect interning and content hashes without adding runtime dependencies.
// The original node must remain in the same arena.
struct Signals : Arena<Signals, SigKind, SigId> {
    std::vector<std::vector<double>> Waveforms;
    std::vector<uint8_t> Orders; // by id
    StringPool Strings;
    // Division, remainder, fmod and remainder-function nodes built with a constant zero divisor.
    std::vector<SigId> DivisionsByZero;

    void Added(SigId);

    // Construct raw nodes; use SimpBinOp for folding.
    SigId MakeBin(BinOpCode op, SigId x, SigId y) { return Make(SigKind::BinOp, uint8_t(op), 0, 0, {x, y}); }
    SigId MakeProj(SigId group, uint32_t branch) { return Make(SigKind::Proj, 0, branch, 0, {group}); }
    bool IsInt(SigId s) const { return KindOf(s) == SigKind::Int; }
    // The definition that a projection reads.
    SigId DefinitionOf(SigId proj) const { return Child(Child(proj, 0), Get(proj).Payload); }

    // Reserve a Rec id before constructing projections; CloseRec may return an existing group.
    SigId OpenRec();
    SigId CloseRec(SigId reserved, std::span<const SigId> branches);

    uint32_t AddWaveform(std::vector<double>);
    const std::vector<double> &WaveformAt(uint32_t i) const { return Waveforms[i]; }

    // 0 literal, 1 `fconstant`, 2 control-rate reader, 3 anything reaching a sample, 4 anything reading recursive state.
    int Order(SigId id) const { return Orders[id]; }

    // Label paths are interned during propagation.
    uint32_t InternStr(std::string_view s) { return Strings.Intern(s); }
    std::string_view Str(uint32_t id) const { return Strings.At(id); }
};

// A set of node ids that clears in constant time, for walks that start often.
struct IdSet {
    std::vector<uint32_t> Stamps;
    uint32_t Now = 1;

    explicit IdSet(size_t size) : Stamps(size, 0) {}

    void Clear() { ++Now; }
    bool contains(size_t i) const { return Stamps[i] == Now; }
    // Return whether the id was inserted.
    bool Insert(size_t i) { return std::exchange(Stamps[i], Now) != Now; }
};

// Visit the nodes on the stack, and the operands of each node that visit returns true for.
template<class Visit> void Walk(const Signals &s, std::vector<SigId> &stack, Visit visit) {
    while (!stack.empty()) {
        const SigId id = stack.back();
        stack.pop_back();
        if (visit(id)) stack.append_range(s.Children(id));
    }
}

// Visit reachable nodes once; returning false prunes traversal at that node.
template<class Visit> void Reachable(const Signals &s, std::span<const SigId> roots, Visit visit) {
    IdSet seen(s.Size());
    std::vector<SigId> stack(roots.begin(), roots.end());
    Walk(s, stack, [&](SigId id) { return seen.Insert(id) && visit(id); });
}

} // namespace faustlens
