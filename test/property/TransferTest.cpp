#include "conformance/Sweep.h"
#include "property/Corpus.h"
#include "runtime/Executors.h"
#include "runtime/Migrate.h"

#include <cctype>
#include <cmath>

using namespace faustlens;
using namespace faustlens::test;

namespace {

struct Playing {
    Session S;
    std::unique_ptr<Graph> Program;
    Plan P;
    UiNode Ui;
    std::unique_ptr<Interp> Dsp;

    // Return null if the source does not compile.
    static std::unique_ptr<Playing> Start(const std::string &path, const std::string &source) {
        auto out = std::make_unique<Playing>();
        out->S.SetBuffer(path, source);
        out->Program = std::make_unique<Graph>(out->S, path);
        if (!out->Program->Ok) return nullptr;
        auto plan = out->Program->Lower();
        if (!plan) return nullptr;
        out->P = *std::move(plan);
        out->Ui = out->Program->Ui();
        out->Dsp = std::make_unique<Interp>(out->P, out->Ui);
        out->Dsp->LoadSoundfiles(nullptr);
        out->Dsp->Init(48000);
        return out;
    }
    Lowered Signals() const { return {P, Program->Sigs, Program->Lowered()}; }
};

// Increase the last number written with a decimal point, or return nothing.
std::string EditNumber(std::string source) {
    const auto digit = [&](size_t i) { return i < source.size() && std::isdigit(uint8_t(source[i])); };
    for (size_t at = source.rfind('.'); at != std::string::npos && at > 0; at = source.rfind('.', at - 1)) {
        if (!digit(at - 1) || !digit(at + 1)) continue;
        size_t end = at + 1;
        while (digit(end)) ++end;
        return source.insert(end, "1");
    }
    return {};
}

} // namespace

TEST_CASE("property/transfer: one edited number keeps nearly all state in the corpus") {
    size_t edits = 0, kept = 0, fresh = 0;
    for (const auto &path : DspPaths()) {
        const auto source = ReadFile(path);
        REQUIRE(source);
        const std::string edited = EditNumber(*source);
        if (edited.empty()) continue;
        const auto before = Playing::Start(path.string(), *source), after = Playing::Start(path.string(), edited);
        if (!before || !after) continue;
        const StateTransfer transfer = MatchState(before->Signals(), after->Signals());
        ++edits;
        kept += transfer.Fields.size();
        fresh += transfer.Fresh;
    }
    CHECK(edits > 50);
    CHECK(kept > 900);
    // Editing a zero coefficient adds a filter that was not there before.
    CHECK(fresh <= 1);
}

// Unrelated programs give the least plausible matches, so any state that a match can produce must be safe to run.
TEST_CASE("property/transfer: state from any program is safe in any other") {
    std::unique_ptr<Playing> previous;
    size_t moved = 0;
    for (const auto &path : DspPaths()) {
        INFO(path.string());
        const auto source = ReadFile(path);
        REQUIRE(source);
        auto next = Playing::Start(path.string(), *source);
        if (!next) continue;
        if (previous) {
            const StateTransfer transfer = MatchState(previous->Signals(), next->Signals());
            TransferState(transfer, *previous->Dsp, *next->Dsp);
            size_t outside = 0;
            for (const FieldTransfer &f : transfer.Fields) {
                const Field &field = next->P.Fields[f.New];
                for (const Scalar v : next->Dsp->FieldState(f.New)) {
                    const double x = field.Nature == Nature::Int ? v.I : v.D;
                    outside += !f.Exact && x != 0 && !(x >= field.Lo && x <= field.Hi);
                }
            }
            CHECK(outside == 0);
            moved += transfer.Fields.size();
        }
        Play(*next->Dsp, 256, std::vector(next->Dsp->Inputs(), std::vector(256, 0.25)));
        previous = std::move(next);
    }
    CHECK(moved > 100);
}
