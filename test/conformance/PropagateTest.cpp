#include "signal/Propagate.h"
#include "conformance/SigCompare.h"
#include "conformance/Sweep.h"

using namespace faustlens;
using namespace faustlens::test;

// FAUST_SIG_NO_NORM disables sum normalization while retaining simplification.
TEST_CASE("signal graphs match the unnormalized reference corpus") {
    ForEachDump<SigFile>(
        ".nonorm.sig", ParseSig,
        [](const SigFile &reference, const Program &program) {
            const auto same = SigIsomorphic(program.Sigs, program.Outs, reference);
            CHECK_MESSAGE(same, (same ? "" : same.error()));
        },
        false
    );
}
