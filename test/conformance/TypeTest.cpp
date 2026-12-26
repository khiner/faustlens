// Compare the supported projection of reference types: nature, variability, and bounds.
#include "signal/Type.h"
#include "conformance/Sweep.h"
#include "signal/Promote.h"

#include <cstdio>
#include <format>
#include <set>
#include <string>

using namespace faustlens;
using namespace faustlens::test;

namespace {

// The reference prints six digits of each bound.
std::string Triple(char nature, char variability, double lo, double hi) { return std::format("{}{} {:g},{:g}", nature, variability, lo, hi); }

// Read one type per node, including repeated types, and return the offending line on failure.
std::expected<std::set<std::string>, std::string> ParseType(std::string_view text) {
    std::set<std::string> out;
    int size = -1, read = 0;
    std::string unread;
    ForEachLine(text, [&](std::string_view raw) {
        const std::string line(Trim(raw));
        char code[6];
        double lo = 0, hi = 0, lsb = 0;
        int end = 0;
        if (line.empty() || std::sscanf(line.c_str(), "Size = %d", &size) == 1) return true;
        if (std::sscanf(line.c_str(), "Type = %5s interval(%lf,%lf,%lf)%n", code, &lo, &hi, &lsb, &end) == 4 && size_t(end) == line.size()) {
            out.insert(Triple(code[0], code[1], lo, hi));
            ++read;
        } else unread = line;
        return unread.empty();
    });
    if (!unread.empty()) return std::unexpected(unread);
    if (read != size) return std::unexpected(std::format("header says {} types, read {}", size, read));
    return out;
}

// Exclude table generators and Rec nodes absent from typed dump entries.
std::set<std::string> OurTriples(const Signals &s, std::span<const SigId> roots) {
    Types types(s);
    const std::vector<Nature> &nat = types.Natures(roots);
    const std::vector<Variability> &var = types.Variabilities(roots);
    const std::vector<Interval> &iv = types.Intervals(roots);
    std::set<std::string> out;
    Reachable(s, roots, [&](SigId id) {
        if (s.KindOf(id) != SigKind::Rec) out.insert(Triple("NR"[nat[id] != Nature::Int], "KB?S"[int(var[id])], iv[id].Lo, iv[id].Hi));
        return s.KindOf(id) != SigKind::Gen;
    });
    return out;
}

} // namespace

TEST_CASE("nature, variability and bounds match the reference corpus") {
    ForEachDump<std::set<std::string>>(".type", ParseType, [](const std::set<std::string> &reference, const Program &program) {
        CHECK(OurTriples(program.Sigs, program.Outs) == reference);
    });
}
