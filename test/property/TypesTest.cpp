#include "conformance/Sweep.h"

using namespace faustlens;
using namespace faustlens::test;

// Compilation asks one table for types after each pass, so most of these nodes were inferred by different queries.
TEST_CASE("property/types: types inferred pass by pass equal those inferred at once") {
    size_t nodes = 0;
    ForEachProgram([&](const std::filesystem::path &, const Program &program) {
        const auto &roots = program.Lowered();
        Types fresh(program.Sigs);
        const auto &nature = program.Types.Natures(roots), &fresh_nature = fresh.Natures(roots);
        const auto &variability = program.Types.Variabilities(roots), &fresh_variability = fresh.Variabilities(roots);
        const auto &interval = program.Types.Intervals(roots), &fresh_interval = fresh.Intervals(roots);
        size_t different = 0;
        Reachable(program.Sigs, roots, [&](SigId id) {
            const Interval &a = interval[id], &b = fresh_interval[id];
            const bool same_interval = a.IsEmpty() ? b.IsEmpty() : a.Lo == b.Lo && a.Hi == b.Hi && a.Lsb == b.Lsb;
            different += nature[id] != fresh_nature[id] || variability[id] != fresh_variability[id] || !same_interval;
            ++nodes;
            return true;
        });
        CHECK(different == 0);
    });
    CHECK(nodes > 10000);
}
