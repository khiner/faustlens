// Compare flattened UI trees with the reference FIR User Interface section.
#include "signal/Ui.h"
#include "conformance/Sweep.h"

#include "doctest.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <map>
#include <string>
#include <vector>

using namespace faustlens;
using namespace faustlens::test;

namespace {

namespace fs = std::filesystem;

const char *KindName(UiKind k) {
    switch (k) {
        case UiKind::Button: return "button";
        case UiKind::Checkbox: return "check";
        case UiKind::VSlider: return "vslider";
        case UiKind::HSlider: return "hslider";
        case UiKind::NumEntry: return "nentry";
        case UiKind::VBargraph: return "vbargraph";
        case UiKind::HBargraph: return "hbargraph";
        case UiKind::Soundfile: return "soundfile";
    }
    return "?";
}

// One line per instruction: its kind, then its strings and numbers.
void Flatten(const UiNode &n, std::vector<std::string> &out) {
    // Read soundfile URLs from the instruction field.
    if (n.Kind == UiKind::Soundfile && !n.IsGroup) {
        const auto url = n.Meta.find("url");
        out.push_back(std::format("soundfile {} {}", n.Label, url == n.Meta.end() || url->second.empty() ? "" : *url->second.begin()));
        return;
    }
    for (const auto &[key, values] : n.Meta)
        for (const std::string &v : values) out.push_back(std::format("meta {} {}", key, v));
    if (n.IsGroup) {
        out.push_back(std::format("open {} {}", "vht"[n.Orient], n.Label));
        for (const UiNode &c : n.Children) Flatten(c, out);
        out.emplace_back("close");
        return;
    }
    std::string s = std::format("{} {}", KindName(n.Kind), n.Label);
    if (n.Kind == UiKind::VBargraph || n.Kind == UiKind::HBargraph) s += std::format(" {:.17g} {:.17g}", n.Min, n.Max);
    else if (n.Kind != UiKind::Button && n.Kind != UiKind::Checkbox) s += std::format(" {:.17g} {:.17g} {:.17g} {:.17g}", n.Init, n.Min, n.Max, n.Step);
    out.push_back(s);
}

// Read the User Interface section of a reference .fir file in the same form, or return the first line that is not a UI instruction.
std::expected<std::vector<std::string>, std::string> ParseUi(std::string_view text) {
    static const std::map<std::string_view, std::string_view> Kinds = {
        {"OpenVerticalBox", "open v"},   {"OpenHorizontalBox", "open h"},      {"OpenTabBox", "open t"},
        {"CloseboxInst", "close"},       {"AddMetaDeclareInst", "meta"},       {"AddButtonInst", "button"},
        {"AddCheckButtonInst", "check"}, {"AddVerticalSlider", "vslider"},     {"AddHorizontalSlider", "hslider"},
        {"AddNumEntry", "nentry"},       {"AddVerticalBargraph", "vbargraph"}, {"AddHorizontalBargraph", "hbargraph"},
        {"AddSoundfile", "soundfile"},
    };
    std::vector<std::string> out;
    std::string unread;
    bool inside = false, ended = false;
    ForEachLine(text, [&](std::string_view raw) {
        const std::string line(Trim(raw));
        if (line.contains("= User Interface end =")) ended = inside;
        else if (line.contains("= User Interface begin =")) inside = true;
        else if (inside && !line.empty() && line != "BlockInst" && line != "EndBlockInst") {
            const size_t name = std::min(line.size(), line.find_first_of("(\""));
            const auto kind = Kinds.find(std::string_view(line).substr(0, name));
            if (kind == Kinds.end()) unread = line;
            else out.emplace_back(kind->second);
            for (size_t i = name; unread.empty() && i < line.size();) {
                if (line[i] == '"') {
                    out.back() += ' ';
                    for (++i; i < line.size() && line[i] != '"'; ++i) {
                        if (line[i] == '\\') ++i;
                        out.back() += line[i];
                    }
                    ++i;
                } else if (std::isdigit(uint8_t(line[i])) || line[i] == '-') {
                    char *end = nullptr;
                    const double value = std::strtod(line.c_str() + i, &end);
                    // Metadata of no widget has a number for one.
                    if (kind->second != "meta") out.back() += std::format(" {:.17g}", value);
                    i = size_t(end - line.c_str());
                } else if (std::isalpha(uint8_t(line[i]))) i = line.find_first_of(",)", i); // the widget's variable
                else ++i;
            }
        }
        return unread.empty() && !ended;
    });
    if (!unread.empty()) return std::unexpected(std::format("unread UI instruction `{}`", unread));
    if (!ended) return std::unexpected("no `User Interface` section");
    return out;
}

} // namespace

TEST_CASE("UI trees match the reference corpus") {
    ForEachDump<std::vector<std::string>>(".fir", ParseUi, [](const std::vector<std::string> &theirs, const Program &program) {
        std::vector<std::string> ours;
        Flatten(program.Ui(), ours);
        CHECK(ours == theirs);
    });
}

TEST_CASE("control paths are unique across the reference corpus") {
    ForEachProgram([](const fs::path &, const Program &program) {
        for (const auto &diagnostic : CheckPaths(program.Ui())) FAIL_CHECK(diagnostic.Payload);
    });
}

TEST_CASE("the three duplicate-path rules, stated apart") {
    // Test programs rejected by the reference outside the accepted corpus.
    const auto check = [](const std::string &src) {
        Program const prog("/u.dsp", src);
        REQUIRE(prog.Ok);
        return CheckPaths(prog.Ui());
    };

    SUBCASE("two inputs on one path is an error") {
        const std::vector<Diagnostic> d = check("process = hslider(\"g\", 0, 0, 1, 0.1) + hslider(\"g\", 1, 0, 2, 0.1);\n");
        REQUIRE(d.size() == 1);
        CHECK(d[0].Severity == Severity::Error);
        CHECK(d[0].Code == Code::PropDuplicatePath);
        CHECK(d[0].Payload.find("'/u/g'") != std::string::npos);
    }
    SUBCASE("an input and a bargraph on one path is an error") {
        // Detect paths that collide after label cleanup.
        const std::vector<Diagnostic> d = check("process = _ * hslider(\"L [unit:dB]\", 0, 0, 1, 0.1) : vbargraph(\"L\", 0, 1);\n");
        REQUIRE(d.size() == 1);
        CHECK(d[0].Severity == Severity::Error);
        CHECK(d[0].Payload.find("an input control and a bargraph") != std::string::npos);
    }
    SUBCASE("two bargraphs on one path is only a warning") {
        const std::vector<Diagnostic> d = check("process = _, _ : vbargraph(\"m\", 0, 1), vbargraph(\"m\", 0, 1);\n");
        REQUIRE(d.size() == 1);
        CHECK(d[0].Severity == Severity::Warning);
        CHECK(d[0].Code == Code::PropDuplicateBargraphPath);
    }
    SUBCASE("groups keep two same-named controls apart") {
        CHECK(check(
                  "process = vgroup(\"a\", hslider(\"g\", 0, 0, 1, 0.1)) + "
                  "vgroup(\"b\", hslider(\"g\", 0, 0, 1, 0.1));\n"
        )
                  .empty());
    }
    SUBCASE("a widget that folds away collides with nothing") {
        CHECK(check(
                  "unused = hslider(\"g\", 0, 0, 1, 0.1);\n"
                  "process = _ * hslider(\"g\", 1, 0, 2, 0.1);\n"
        )
                  .empty());
    }
}
