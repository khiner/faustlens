#pragma once

#include "Flat.h"
#include "box/Box.h"
#include "box/Label.h"
#include "signal/Signal.h"
#include "syntax/Diagnostic.h"
#include "syntax/Term.h"

#include <cstdint>
#include <string_view>
#include <vector>

namespace faustlens {

enum class UiKind : uint8_t { Button, Checkbox, VSlider, HSlider, NumEntry, VBargraph, HBargraph, Soundfile };

// Preserve group orientation separately from the interned label path; path segments are outermost first.
struct UiItem {
    std::vector<PathSeg> Path;
    UiKind Kind = UiKind::Button;
    double Init = 0, Min = 0, Max = 0, Step = 0;
    // Widget payload identity survives signal normalization.
    uint32_t Label = 0;
    ValueId Origin = NoTerm; // the expression that declared it
};

struct Propagator {
    const Boxes &Boxes;
    const Terms &Terms;
    Signals &Sigs;
    std::vector<Diagnostic> Diags;
    MathBindings Math{MathBindings::LateBound};
    uint64_t RequiredMath{0};
    // Propagate as the reference does when it evaluates a constant: an unbound slot is an input,
    // and a group member that does not read its group is output without a projection.
    // Otherwise an unbound slot is an error and every member is output as a projection.
    bool Constants = false;

    // Stacks as interned linked frames, so equal stacks have one id. Zero is the empty stack.
    struct Stacks {
        struct Frame {
            uint32_t Parent = 0, Key = 0, Value = 0;
            bool operator==(const Frame &) const = default;
        };
        std::vector<Frame> Frames{{}};
        HashIndex Index;
        uint32_t Push(uint32_t parent, uint32_t key, uint32_t value);
    };
    // Signals bound to the symbolic slots in scope, and labels and forms of the enclosing groups.
    Stacks Slots, Paths;
    uint32_t SlotsNow = 0, PathNow = 0;
    std::vector<PathSeg> Groups; // the segments of PathNow, outermost first
    std::vector<UiItem> Ui;

    Propagator(const faustlens::Boxes &b, const faustlens::Terms &t, Signals &s, MathBindings math = MathBindings::LateBound)
        : Boxes(b), Terms(t), Sigs(s), Math(math) {}

    std::vector<SigId> Run(BoxId box, int32_t inputs);

    // The outputs of a box for its inputs, slot bindings and group path. Pool holds inputs, then outputs.
    struct Result {
        BoxId Box = 0;
        uint32_t Slots = 0, Path = 0;
        uint32_t In = 0, InCount = 0, Out = 0, OutCount = 0;
    };
    std::vector<Result> Results;
    std::vector<SigId> Pool;
    HashIndex Memo;

    uint32_t Widget(BoxId, UiKind, const Bounds & = {});

    // Fold literal-only arguments except Select2; apply other rules in Simplify.
    SigId Bin(BinOpCode, SigId, SigId);
    SigId Delay(SigId, SigId);
    SigId Delay1(SigId);
    SigId Select2(SigId sel, SigId, SigId);

    std::vector<SigId> Propagate(BoxId, std::vector<SigId> in);
    std::vector<SigId> Real(BoxId, std::vector<SigId> &in);
    std::vector<SigId> Fail(BoxId, std::string_view why);
};

} // namespace faustlens
