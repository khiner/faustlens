#pragma once

#include "Flat.h"
#include "circuit/Circuit.h"
#include "circuit/Label.h"
#include "signal/Signal.h"

#include <cstdint>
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
    CircuitId Circuit = NoCircuit;
};

struct Propagator {
    const Circuits &Circuits;
    Signals &Sigs;
    MathBindings Math{MathBindings::LateBound};
    uint64_t RequiredMath{0};
    // Propagate as the reference does when it evaluates a constant: a group member that does not read its group
    // is output without a projection. Otherwise every member is output as a projection.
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

    Propagator(const faustlens::Circuits &c, Signals &s, MathBindings math = MathBindings::LateBound) : Circuits(c), Sigs(s), Math(math) {}

    // Return the outputs of a circuit for the program's inputs.
    std::vector<SigId> Run(CircuitId);

    // The outputs of a circuit for its inputs, slot bindings and group path. Pool holds inputs, then outputs.
    struct Result {
        CircuitId Circuit = 0;
        uint32_t Slots = 0, Path = 0;
        uint32_t In = 0, InCount = 0, Out = 0, OutCount = 0;
    };
    std::vector<Result> Results;
    std::vector<SigId> Pool;
    HashIndex Memo;

    uint32_t Widget(CircuitId, UiKind, double init = 0, double min = 0, double max = 0, double step = 0);

    // Fold literal-only arguments except Select2; apply other rules in Simplify.
    SigId Bin(BinOpCode, SigId, SigId);
    SigId Delay(SigId, SigId);
    SigId Delay1(SigId);
    SigId Select2(SigId sel, SigId, SigId);

    std::vector<SigId> Propagate(CircuitId, std::vector<SigId> in);
    std::vector<SigId> Real(CircuitId, std::vector<SigId> &in);
};

} // namespace faustlens
