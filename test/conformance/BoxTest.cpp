#include "conformance/BoxCompare.h"
#include "conformance/Sweep.h"

using namespace faustlens;
using namespace faustlens::test;

TEST_CASE("reference diagrams preserve metadata and channel counts") {
    ForEachProgram([](const std::filesystem::path &path, const Program &program) {
        const auto box = OracleDir() / (path.stem().string() + ".box");
        REQUIRE(std::filesystem::is_regular_file(box));
        const Program printed(box);
        REQUIRE(printed.Ok);
        CHECK(program.Arity.Ins == printed.Arity.Ins);
        CHECK(program.Arity.Outs == printed.Arity.Outs);
        const auto declares = SameDeclares(program.Eval.Metadata, printed.Eval.Metadata);
        CHECK_MESSAGE(declares, (declares ? "" : declares.error()));
    });
}
