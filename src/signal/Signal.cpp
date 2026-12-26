#include "signal/Signal.h"

#include <algorithm>
#include <array>
#include <string_view>

namespace faustlens {
namespace {

constexpr std::array<std::string_view, size_t(SigKind::Count_)> KindNames = {
    "Int",
    "Real",
    "Waveform",
    "FConst",
    "FVar",
    "Input",
    "BinOp",
    "Delay1",
    "Delay",
    "Prefix",
    "IntCast",
    "FloatCast",
    "Select2",
    "WRTbl",
    "RDTbl",
    "Gen",
    "Button",
    "Checkbox",
    "VSlider",
    "HSlider",
    "NumEntry",
    "VBargraph",
    "HBargraph",
    "Soundfile",
    "SoundfileLength",
    "SoundfileRate",
    "SoundfileBuffer",
    "FFun",
    "Attach",
    "Control",
    "Rec",
    "Proj",
    "Extended"
};

constexpr std::array<std::string_view, size_t(BinOpCode::Count_)> BinOpNames = {
    "+", "-", "*", "/", "%", "<<", ">>", ">>>", ">", "<", ">=", "<=", "==", "!=", "&", "|", "^",
};

constexpr std::array<std::string_view, size_t(Ext::Count_)> ExtNames = {
    "abs",   "acos", "acosh", "asin", "asinh",     "atan", "atan2", "atanh", "ceil", "cos",  "cosh", "exp",  "floor",        "fmod",   "log",
    "log10", "max",  "min",   "pow",  "remainder", "rint", "round", "sin",   "sinh", "sqrt", "tan",  "tanh", "assertbounds", "lowest", "highest",
};

// The order of a node apart from its children.
int OwnOrder(SigKind k) {
    if (IsWidget(k)) return 2;
    switch (k) {
        case SigKind::FConst:
        case SigKind::Attach: return 1;
        case SigKind::FVar:
        case SigKind::SoundfileLength:
        case SigKind::SoundfileRate: return 2;
        // Table reads have sample order even at constant indices.
        case SigKind::Waveform:
        case SigKind::Input:
        case SigKind::Delay1:
        case SigKind::Delay:
        case SigKind::Prefix:
        case SigKind::Gen:
        case SigKind::RDTbl:
        case SigKind::WRTbl:
        case SigKind::FFun:
        case SigKind::SoundfileBuffer: return 3;
        // A projection depends on recursive state.
        case SigKind::Rec:
        case SigKind::Proj: return 4;
        default: return 0;
    }
}

} // namespace

std::string_view SigKindName(SigKind k) { return KindNames[size_t(k)]; }
std::string_view BinOpName(BinOpCode b) { return BinOpNames[size_t(b)]; }
std::string_view ExtName(Ext e) { return ExtNames[size_t(e)]; }

void Signals::Added(SigId id) {
    int order = OwnOrder(KindOf(id));
    // A projection's order does not depend on its group.
    for (const SigId c : Children(id)) order = std::max(order, Order(c));
    Orders.push_back(uint8_t(order));
}

// Reserve incomplete recursive groups without interning them.
SigId Signals::OpenRec() {
    const SigId id = SigId(Nodes.size());
    Nodes.push_back({uint8_t(SigKind::Rec), 0, 0, /*aux=*/1, 0, 0}); // "still open"
    Orders.push_back(uint8_t(OwnOrder(SigKind::Rec)));
    return id;
}

SigId Signals::CloseRec(SigId reserved, std::span<const SigId> branches) {
    const uint64_t hash = HashOf(SigKind::Rec, 0, 0, 0, branches, reserved);

    // Merge groups with identical branch ids to preserve reference group identity.
    const SigId closed = Index.Find(hash, [&](SigId id) {
        return KindOf(id) == SigKind::Rec && std::ranges::equal(branches, Children(id), [&](SigId a, SigId b) { return a == reserved ? b == id : a == b; });
    });
    if (closed != NotFound) return closed;

    Node &n = Nodes[reserved];
    n.Aux = 0;
    n.Children = uint32_t(ChildPool.size());
    n.ChildCount = uint32_t(branches.size());
    ChildPool.insert(ChildPool.end(), branches.begin(), branches.end());
    Index.Insert(hash, reserved);
    return reserved;
}

uint32_t Signals::AddWaveform(std::vector<double> w) {
    Waveforms.push_back(std::move(w));
    return uint32_t(Waveforms.size() - 1);
}

} // namespace faustlens
