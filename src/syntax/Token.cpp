#include "syntax/Token.h"

#include <algorithm>
#include <array>

namespace faustlens {
namespace {

struct Row {
    std::string_view Name, Text;
};

// In the order of the tokens.
constexpr Row Rows[] = {
    {"Whitespace"},
    {"LineComment"},
    {"BlockComment"},
    {"LstSkipped"},
    {"BDoc", "<mdoc>"},
    {"EDoc", "</mdoc>"},
    {"DocChar"},
    {"BEqn", "<equation>"},
    {"EEqn", "</equation>"},
    {"BDgm", "<diagram>"},
    {"EDgm", "</diagram>"},
    {"BMetadata", "<metadata>"},
    {"EMetadata", "</metadata>"},
    {"Notice", "<notice/>"},
    {"BLst", "<listing"},
    {"ELst", "/>"},
    {"LstTrue", "true"},
    {"LstFalse", "false"},
    {"LstDependencies", "dependencies"},
    {"LstMdoctags", "mdoctags"},
    {"LstDistributed", "distributed"},
    {"LstEq", "="},
    {"LstQ", "\""},
    {"Int"},
    {"Float"},
    {"Seq", ":"},
    {"Par", ","},
    {"Split", "<:"},
    {"Mix", ":>"},
    {"Rec", "~"},
    {"Add", "+"},
    {"Sub", "-"},
    {"Mul", "*"},
    {"Div", "/"},
    {"Mod", "%"},
    {"FDelay", "@"},
    {"Delay1", "'"},
    {"And", "&"},
    {"Or", "|"},
    {"Xor", "xor"},
    {"Lsh", "<<"},
    {"Rsh", ">>"},
    {"Lt", "<"},
    {"Le", "<="},
    {"Gt", ">"},
    {"Ge", ">="},
    {"Eq", "=="},
    {"Ne", "!="},
    {"Wire", "_"},
    {"Cut", "!"},
    {"EndDef", ";"},
    {"Def", "="},
    {"LPar", "("},
    {"RPar", ")"},
    {"LBraq", "{"},
    {"RBraq", "}"},
    {"LCroc", "["},
    {"RCroc", "]"},
    {"Lambda", "\\"},
    {"Dot", "."},
    {"With", "with"},
    {"LetRec", "letrec"},
    {"Where", "where"},
    {"Mem", "mem"},
    {"Prefix", "prefix"},
    {"IntCast", "int"},
    {"FloatCast", "float"},
    {"NoTypeCast", "any"},
    {"RdTbl", "rdtable"},
    {"RwTbl", "rwtable"},
    {"Select2", "select2"},
    {"Select3", "select3"},
    {"FFunction", "ffunction"},
    {"FConstant", "fconstant"},
    {"FVariable", "fvariable"},
    {"Button", "button"},
    {"Checkbox", "checkbox"},
    {"VSlider", "vslider"},
    {"HSlider", "hslider"},
    {"NEntry", "nentry"},
    {"VGroup", "vgroup"},
    {"HGroup", "hgroup"},
    {"TGroup", "tgroup"},
    {"VBargraph", "vbargraph"},
    {"HBargraph", "hbargraph"},
    {"Soundfile", "soundfile"},
    {"Attach", "attach"},
    {"Modulate", "minput"},
    {"Acos", "acos"},
    {"Asin", "asin"},
    {"Atan", "atan"},
    {"Atan2", "atan2"},
    {"Cos", "cos"},
    {"Sin", "sin"},
    {"Tan", "tan"},
    {"Exp", "exp"},
    {"Log", "log"},
    {"Log10", "log10"},
    {"PowOp", "^"},
    {"PowFun", "pow"},
    {"Sqrt", "sqrt"},
    {"Abs", "abs"},
    {"Min", "min"},
    {"Max", "max"},
    {"Fmod", "fmod"},
    {"Remainder", "remainder"},
    {"Floor", "floor"},
    {"Ceil", "ceil"},
    {"Rint", "rint"},
    {"Round", "round"},
    {"ISeq", "seq"},
    {"IPar", "par"},
    {"ISum", "sum"},
    {"IProd", "prod"},
    {"Inputs", "inputs"},
    {"Outputs", "outputs"},
    {"Import", "import"},
    {"Component", "component"},
    {"Library", "library"},
    {"Environment", "environment"},
    {"Waveform", "waveform"},
    {"Route", "route"},
    {"Enable", "enable"},
    {"Control", "control"},
    {"Declare", "declare"},
    {"Case", "case"},
    {"Arrow", "=>"},
    {"LApply", "->"},
    {"AssertBounds", "assertbounds"},
    {"Lowest", "lowest"},
    {"Highest", "highest"},
    {"FloatMode", "singleprecision"},
    {"DoubleMode", "doubleprecision"},
    {"QuadMode", "quadprecision"},
    {"FixedPointMode", "fixedpointprecision"},
    {"Ident"},
    {"String"},
    {"FString"},
    {"Unknown"},
    {"Eof"},
};
static_assert(std::size(Rows) == TokenKindCount);

constexpr bool IsWord(std::string_view s) {
    if (s.empty() || s.front() < 'a' || s.front() > 'z') return false;
    for (const char c : s)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return false;
    return true;
}

constexpr bool IsListingOnly(Tok t) { return t >= Tok::LstTrue && t <= Tok::LstQ; }

constexpr bool IsKeyword(size_t i) { return IsWord(Rows[i].Text) && !IsListingOnly(Tok(i)); }

constexpr size_t KeywordCount = [] {
    size_t n = 0;
    for (size_t i = 0; i < std::size(Rows); ++i) n += IsKeyword(i) ? 1 : 0;
    return n;
}();

constexpr std::array<Spelling, KeywordCount> KeywordTable = [] {
    std::array<Spelling, KeywordCount> out{};
    size_t n = 0;
    for (size_t i = 0; i < std::size(Rows); ++i)
        if (IsKeyword(i)) out[n++] = {Rows[i].Text, Tok(i)};
    std::ranges::sort(out, [](const Spelling &a, const Spelling &b) { return a.Text < b.Text; });
    return out;
}();
static_assert(KeywordTable.size() == 73);

} // namespace

std::string_view TokenText(Tok k) { return Rows[size_t(k)].Text; }
std::string_view TokenName(Tok k) { return Rows[size_t(k)].Name; }

std::span<const Spelling> Keywords() { return KeywordTable; }

} // namespace faustlens
