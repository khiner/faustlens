#include "conformance/Sweep.h"
#include "property/Corpus.h"
#include "runtime/Executors.h"
#include "signal/Plan.h"
#include "signal/Ui.h"

#include "doctest.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <set>
#include <string>
#include <vector>

using namespace faustlens;
using namespace faustlens::test;

namespace {

namespace fs = std::filesystem;

constexpr int32_t Block = 64, Settle = 2;

double Elsewhere(const UiNode &w) {
    if (w.Kind == UiKind::Button || w.Kind == UiKind::Checkbox) return w.Init == 0 ? 1 : 0;
    return w.Init == w.Max ? w.Min : w.Max;
}

// Run settling blocks, write one control, and return the next block's outputs.
template<class Backend> std::vector<std::vector<double>> After(const Plan &p, const UiNode &ui, uint32_t write, double value) {
    auto dsp = MakeExecutor<Backend>(p, ui);
    dsp->Init(44100);
    std::vector<std::vector<double>> in(dsp->Inputs(), std::vector<double>(Block)), out;
    for (int32_t b = 0; b <= Settle; ++b) {
        // Sine input provides a continuous signal during control measurements.
        for (auto &channel : in)
            for (int32_t i = 0; i < Block; ++i) channel[i] = 0.25 * std::sin(2 * M_PI * 440.0 * (b * Block + i) / 44100.0);
        if (b == Settle) dsp->SetControl(write, value);
        out = Play(*dsp, Block, in);
    }
    return out;
}

// Return the outputs that a control moves without their reading it.
template<class Backend> std::vector<std::string> Measure(const fs::path &path) {
    const Program prog(path);
    if (!prog.Ok) return {"program did not compile"};
    const auto plan = prog.Lower();
    if (!plan) return {plan.error()};

    std::vector<std::set<uint32_t>> depends(prog.Outs.size());
    for (size_t c = 0; c < prog.Outs.size(); ++c)
        Reachable(prog.Sigs, std::array{prog.Outs[c]}, [&](SigId id) {
            if (IsLabelled(prog.Sigs.KindOf(id))) depends[c].insert(prog.Sigs.Get(id).Payload);
            return true;
        });

    std::vector<std::string> bad;
    const UiNode ui = prog.Ui();
    const auto base = After<Backend>(*plan, ui, NoValue, 0);
    ForEachWidget(ui, [&](const UiNode &w) {
        if (w.Kind >= UiKind::VBargraph) return;
        const auto moved = After<Backend>(*plan, ui, w.WidgetLabel, Elsewhere(w));
        for (size_t c = 0; c < moved.size(); ++c)
            if (moved[c] != base[c] && !depends[c].contains(w.WidgetLabel))
                bad.push_back(std::format("writing `{}` moved output {}, which does not read it", w.Label, c));
    });
    return bad;
}

} // namespace

TEST_CASE_TEMPLATE("control changes affect only dependent outputs", Backend, FAUSTLENS_TEST_EXECUTORS) {
    const auto paths = DspPaths();
    REQUIRE(paths.size() == 101);
    const auto results = MapEach<std::vector<std::string>>(paths, Measure<Backend>);
    for (size_t i = 0; i < paths.size(); ++i) {
        INFO(paths[i].string());
        for (const auto &error : results[i]) FAIL_CHECK(error);
    }
}
