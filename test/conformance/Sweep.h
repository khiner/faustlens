#pragma once

#include "property/Corpus.h"
#include "runtime/Migrate.h"
#include "signal/Graph.h"

#include "doctest.h"

#include <cstdlib>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace faustlens::test {

inline std::filesystem::path OracleDir() {
    if (const char *env = std::getenv("FAUSTLENS_ORACLE_DIR")) return env;
    return std::filesystem::path(FAUSTLENS_BUILD_DIR) / "oracle";
}

// Construct the session before the graph that reads it.
struct ProgramSession {
    mutable Session Session;
};
struct Program : ProgramSession, Graph {
    // Load the corpus file when source is empty; otherwise compile source under path.
    explicit Program(const std::filesystem::path &path, std::string source = {}, bool add_normal_form = true, MathBindings math = MathBindings::LateBound)
        : Graph(Session, Prepare(Session, path, std::move(source)), add_normal_form, math) {}

    static std::string Prepare(faustlens::Session &s, const std::filesystem::path &path, std::string source) {
        if (source.empty()) {
            s.AddSearchPath(ImpulseDir() / "dsp");
            return std::filesystem::weakly_canonical(path).string();
        }
        s.SetBuffer(path.string(), std::move(source));
        return path.string();
    }
};

// A program under test with its plan.
struct Planned : Program {
    faustlens::Plan Plan;
    UiNode Ui;

    explicit Planned(const std::string &source) : Program("/program.dsp", source) {
        REQUIRE(Ok);
        auto plan = Lower();
        REQUIRE_MESSAGE(plan, (plan ? "" : plan.error()));
        Plan = *std::move(plan);
        Ui = Graph::Ui();
    }
    faustlens::Lowered Signals() const { return {Plan, Sigs, Graph::Lowered()}; }
};

// Visit every reference program, each of which compiles to signals.
template<class Body> void ForEachProgram(Body body, bool normalized = true) {
    const auto paths = DspPaths();
    REQUIRE(paths.size() == 101);
    for (const auto &path : paths) {
        INFO(path.string());
        const Program program(path, {}, normalized);
        REQUIRE(program.Ok);
        body(path, program);
    }
}

// Visit every reference program with one of its dumps.
template<class File, class Body>
void ForEachDump(const char *suffix, std::expected<File, std::string> (*parse)(std::string_view), Body body, bool normalized = true) {
    ForEachProgram(
        [&](const std::filesystem::path &path, const Program &program) {
            const auto dump = OracleDir() / (path.stem().string() + suffix);
            INFO(dump.string());
            REQUIRE_MESSAGE(std::filesystem::is_regular_file(dump), "run test/conformance/regenerate_oracle.sh first");
            const auto reference = parse(ReadText(dump));
            REQUIRE_MESSAGE(reference, (reference ? "" : reference.error()));
            body(*reference, program);
        },
        normalized
    );
}

} // namespace faustlens::test
