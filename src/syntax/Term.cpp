#include "syntax/Term.h"

#include <algorithm>
#include <array>

namespace faustlens {
namespace {

constexpr std::array<std::string_view, size_t(Kind::Count_)> KindNames = {
    "Program",     "Import",       "Declare",     "DeclareDef", "Definition",    "Clause",      "RecDef",    "MdocBlock", "MdocProse",     "MdocEquation",
    "MdocDiagram", "MdocMetadata", "MdocListing", "MdocNotice", "Seq",           "Par",         "Split",     "Merge",     "RecComp",       "BinOp",
    "Delay1",      "NegIdent",     "With",        "LetRec",     "ModifLocalDef", "Apply",       "Access",    "Lambda",    "Case",          "Rule",
    "Modulation",  "Modulator",    "Iterate",     "Inputs",     "Outputs",       "Environment", "Component", "Library",   "Waveform",      "Route",
    "Hole",        "Int",          "Real",        "Ident",      "Str",           "Prim",        "Button",    "Checkbox",  "NumericWidget", "Bargraph",
    "Group",       "SoundfileBox", "FFun",        "FConst",     "FVar",
};

// The token that writes each primitive.
constexpr std::array<Tok, size_t(Prim::Count_)> PrimTokens = {
    Tok::Wire,   Tok::Cut,    Tok::Mem,    Tok::Prefix,  Tok::IntCast, Tok::FloatCast, Tok::Add,     Tok::Sub,          Tok::Mul,    Tok::Div,       Tok::Mod,
    Tok::FDelay, Tok::And,    Tok::Or,     Tok::Xor,     Tok::Lsh,     Tok::Rsh,       Tok::Lt,      Tok::Le,           Tok::Gt,     Tok::Ge,        Tok::Eq,
    Tok::Ne,     Tok::Attach, Tok::Enable, Tok::Control, Tok::Acos,    Tok::Asin,      Tok::Atan,    Tok::Atan2,        Tok::Cos,    Tok::Sin,       Tok::Tan,
    Tok::Exp,    Tok::Log,    Tok::Log10,  Tok::PowOp,   Tok::Sqrt,    Tok::Abs,       Tok::Min,     Tok::Max,          Tok::Fmod,   Tok::Remainder, Tok::Floor,
    Tok::Ceil,   Tok::Rint,   Tok::Round,  Tok::RdTbl,   Tok::RwTbl,   Tok::Select2,   Tok::Select3, Tok::AssertBounds, Tok::Lowest, Tok::Highest,
};

constexpr std::array<Prim, TokenKindCount> TokenPrims = [] {
    std::array<Prim, TokenKindCount> prims{};
    prims.fill(Prim::Count_);
    for (size_t p = 0; p < PrimTokens.size(); ++p) prims[size_t(PrimTokens[p])] = Prim(p);
    prims[size_t(Tok::PowFun)] = Prim::Pow;
    return prims;
}();

} // namespace

std::string_view KindName(Kind k) { return KindNames[size_t(k)]; }

std::string_view PrimText(Prim p) { return TokenText(PrimTokens[size_t(p)]); }
Prim PrimForToken(Tok t) { return TokenPrims[size_t(t)]; }

std::optional<std::vector<ValueId>> ParamsOf(Terms &terms, ValueId function) {
    std::vector<ValueId> params;
    for (uint32_t i = 0; i + 1 < terms.Get(function).ChildCount; ++i) {
        const ValueId param = terms.Child(function, i);
        if (terms.KindOf(param) != Kind::Ident && terms.KindOf(param) != Kind::Str) return std::nullopt;
        const ValueId name = terms.MakeLeaf(Kind::Str, terms.Get(param).Payload);
        if (std::ranges::contains(params, name)) return std::nullopt;
        params.push_back(name);
    }
    return params;
}

std::vector<RefId> RefTree::Chain(uint32_t offset) const {
    std::vector<RefId> out;
    for (RefId at = Root(); at != NoRef && offset >= Refs[at].OuterBegin && offset < Refs[at].OuterEnd;) {
        out.push_back(at);
        // Children are in order and apart, so only the last one that starts by the offset can contain it.
        const auto kids = Children(at);
        const auto after = std::ranges::upper_bound(kids, offset, {}, [this](RefId r) { return Refs[r].OuterBegin; });
        at = after == kids.begin() ? NoRef : *std::prev(after);
    }
    std::ranges::reverse(out);
    return out;
}

std::vector<RefId> RefTree::PathTo(RefId r) const {
    if (r >= Refs.size()) return {};
    std::vector<RefId> out{Root()};
    // In preorder, a ref lies in the last child that does not start after it.
    while (out.back() != r) out.push_back(*std::prev(std::ranges::upper_bound(Children(out.back()), r)));
    return out;
}

} // namespace faustlens
