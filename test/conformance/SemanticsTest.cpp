#include "conformance/Sweep.h"
#include "runtime/Executors.h"
#include "signal/Plan.h"
#include "signal/Ui.h"

#include "doctest.h"

#include <cmath>
#include <cstdint>
#include <format>
#include <string>
#include <vector>

using namespace faustlens;
using namespace faustlens::test;

namespace {

struct Probe {
    const char *Clause;
    const char *Source;
    std::vector<std::vector<double>> In, Want;
    const char *Reject = nullptr;
};

const double Inf = std::numeric_limits<double>::infinity();
const double Nan = std::numeric_limits<double>::quiet_NaN();

const std::vector<Probe> &Probes() {
    static const std::vector<Probe> probes = {
        {"`/` always yields a float, even for two integers", "process = int(_) / int(_);", {{3}, {2}}, {{1.5}}},
        {"`%` is C signed remainder: the sign follows the dividend", "process = int(_) % int(_);", {{-7, 7, -7}, {3, -3, -3}}, {{-1, 1, -1}}},
        {"`>>` is arithmetic, not logical", "process = int(_) >> int(_);", {{-8, -1}, {1, 1}}, {{-4, -1}}},
        {"`^` yields the join, so `int ^ int` is an int, computed in binary64 and rounded to nearest",
         "process = int(_) ^ int(_);",
         {{2, 2, 3, -2, 25}, {3, -1, -1, -1, 6}},
         {{8, 0, 0, 0, 244140625}}},
        {"the integer arm of the `pow` expansion multiplies in int and wraps", "process = int(_) ^ 3;", {{2000}}, {{-589934592}}},
        {"division by a run-time zero is unguarded: floats go to infinity per IEEE", "process = _ / _;", {{1}, {0}}, {{Inf}}},
        {"a constant zero divisor is an error", "process = _ / (1 - 1);", {}, {}, "prop/division-by-zero: /"},
        {"a zero divisor is an error where it is multiplied by zero", "process = _ + 0 * (_ / 0);", {}, {}, "prop/division-by-zero: /"},
        {"a constant zero modulus is an error in an unused branch", "process = _ <: _, (_ % 0 : !);", {}, {}, "prop/division-by-zero: %"},
        {"`fmod` by a constant zero is an error", "process = fmod(_, 0.0);", {}, {}, "prop/division-by-zero: fmod"},
        {"`remainder` by a constant zero is an error", "process = remainder(_, 0);", {}, {}, "prop/division-by-zero: remainder"},
        {"a slider fixed at zero is a zero divisor", "process = _ / hslider(\"z\", 0, 0, 0, 1);", {}, {}, "a divisor is zero after constant propagation"},
        {"a program without outputs is an error", "process = _ : !;", {}, {}, "prop/no-output"},
        {"a constant power is an int only for a positive int exponent",
         "process = 2 ^ 3 / 3 : int, 2 ^ -1, (2 ^ 0) / 2, 3 ^ -2 + 1;",
         {},
         {{2}, {0.5}, {0.5}, {1 + 1.0 / 9}}},
        {"a pattern argument is the constant its signal simplifies to",
         "f(2) = 10; f(0) = 30; f(n) = 20; h = hslider(\"x\", 0, 0, 1, 1); process = f(0 * h + 2), f(h - h), f(select2(1, h, 2)), f(2 : mem);",
         {},
         {{10}, {30}, {10}, {20}}},
        {"a constant keeps the nature of its simplified signal",
         "f(3) = 10; f(3.0) = 30; f(n) = 20; process = f(3 : enable(_, 1)), f(lowest(hslider(\"x\", 3, 3, 7, 1))), f(3.7 : int);",
         {},
         {{10}, {30}, {10}}},
        {"an iteration count and a widget bound read a waveform's size",
         "n = waveform{1, 2, 3, 4} : _ / 2, !; process = par(i, n, _), hslider(\"x\", n, n, n, 1);",
         {{5}, {6}},
         {{5}, {6}, {2}}},
        {"a constant drops a group member that does not read its group", "process = par(i, 2 : + ~ (_ : !, 0), _);", {{5}, {6}}, {{5}, {6}}},
        {"a recursive signal is not a constant", "process = par(i, 1 : + ~ *(0), _);", {}, {}, "eval/non-constant-iteration-count"},
        {"a constant zero divisor in an unused argument is an error",
         "f(x) = 1; process = f(hslider(\"x\", 0, 0, 1, 1) / 0);",
         {},
         {},
         "prop/division-by-zero: /"},
        {"a route's sizes are constants after propagation alone", "n = waveform{7, 8} : _, !; process = route(n + 0, 2, 1, n, 2, 1);", {{1}, {2}}, {{2}, {1}}},
        {"a sign and a number separated by whitespace or a comment are one literal",
         "process = - 0.05, + 3, - /* c */ 2, abs(-\n7);",
         {},
         {{-0.05}, {3}, {-2}, {7}}},
        {"constant integer arithmetic wraps", "process = 479001600 * 13, 2147483647 + 1, -2147483647 - 2;", {}, {{1932053504}, {-2147483648.0}, {2147483647}}},
        {"integer arithmetic wraps rather than saturating", "process = int(_) * int(_);", {{100000}, {100000}}, {{1410065408}}},

        {"`int(x)` truncates toward zero, never rounds", "process = int(_);", {{2.7, -2.7, 2.5, -0.5}}, {{2, -2, 2, 0}}},
        // Use the reference -cir float-to-int rewrite for cases where backends disagree.
        {"float-to-int out of range saturates and NaN converts to zero", "process = int(_);", {{1e18, -1e18, Nan}}, {{2147483647, -2147483648, 0}}},
        {"select2 chooses its first integer value only for selector zero",
         "process = select2(int(_), int(_), -7);",
         {{0, 1, 2, -1}, {4, 5, 6, 7}},
         {{4, -7, -7, -7}}},
        {"select3 chooses real values without arithmetic on unselected values",
         "process = select3(int(_), _, -0.0, 7.5);",
         {{0, 1, 2}, {Nan, Inf, -Inf}},
         {{Nan, -0.0, 7.5}}},

        {"`:>` sums: output bus b takes inputs b, b + n, b + 2n, ...", "process = _,_,_,_ :> _,_;", {{1}, {2}, {10}, {20}}, {{11}, {22}}},
        {"`<:` replicates modulo the input count", "process = _,_ <: _,_,_,_;", {{1}, {2}}, {{1}, {2}, {1}, {2}}},
        {"`route` is 1-based, additive, and drops an out-of-range entry silently", "process = _,_ : route(2,2, 1,1, 2,1, 3,2);", {{1}, {2}}, {{3}, {0}}},

        {"within a sample an `rwtable` write happens before the read", "process = rwtable(4, 0.0, 0, _, 0);", {{7, 8, 9}}, {{7, 8, 9}}},
        {"a table index the interval cannot prove in range is clamped, not wrapped",
         "process = waveform{10,20,30,40}, int(_) : rdtable;",
         {{0, 3, 100, -5}},
         {{10, 40, 40, 10}}},

        {"a recursive group's output is read undelayed, the `mem` sitting in the body", "process = + ~ _;", {{1, 1, 1}}, {{1, 2, 3}}},
        {"an unbounded delay index is a compile error, not a widened allocation", "process = _ @ int(_);", {}, {}, "delay index is not in [0, INT_MAX)"},
        {"a delay reads the history of an `attach`",
         "process = attach(_, abs) <: mem, @(2), @(20);",
         {{1, 2, 3, 4}, {9, 9, 9, 9}},
         {{0, 1, 2, 3}, {0, 0, 1, 2}, {0, 0, 0, 0}}},
        {"a delay line initializes to zero", "process = _';", {{1, 2, 3}}, {{0, 1, 2}}},
        {"except under `prefix`, where it initializes to the given value", "process = prefix(0.5, _);", {{1, 2, 3}}, {{0.5, 1, 2}}},
        {"a delay amount clamped from an audio input keeps history for the whole clamp",
         "process = _ @ max(0, min(3, int(_)));",
         {{1, 2, 3, 4, 5, 6}, {0, 3, 3, 1, 9, 2}},
         {{1, 0, 0, 3, 2, 4}}},
        {"a feedback loop reads a delay line fed by its own current output",
         "process = (+ : @(2)) ~ (*(0.5) : (+ ~ *(0.5)));",
         {{1, 0, 0, 0, 0, 0, 0, 0, 0}},
         {{0, 0, 1, 0, 0, 0.5, 0.25, 0.125, 0.3125}}},
        {"a control with one possible value folds to that value", "process = _ * hslider(\"a\", 3, 3, 3, 1);", {{1, 2}}, {{3, 6}}},
        {"a guarded value keeps its last computed result while the guard is false",
         "process = control(_, _ > 0.5);",
         {{1, 2, 3, 4}, {1, 0, 0, 1}},
         {{1, 1, 1, 4}}},

        {"a soundfile that does not load is 1024 silent frames at 44100, per part",
         "process = 0, 0 : soundfile(\"nothing-here\", 1);",
         {},
         {{1024}, {44100}, {0}}},
    };
    return probes;
}

bool Same(double got, double want) {
    if (std::isnan(want)) return std::isnan(got);
    return got == want;
}

template<class Backend> std::string Run(const Probe &p, std::vector<std::vector<double>> &got) {
    Program const prog("/probe.dsp", p.Source);
    if (!prog.Ok) {
        const std::vector<Diagnostic> diags = prog.Prop.Diags.empty() ? prog.Session.Diagnostics() : prog.Prop.Diags;
        if (diags.empty()) return "did not evaluate";
        return std::format("did not evaluate: {}: {}", CodeName(diags.front().Code), diags.front().Payload);
    }
    const auto lowered = prog.Lower();
    if (!lowered) return std::format("did not lower: {}", lowered.error());
    const Plan &plan = *lowered;
    if (size_t(plan.Inputs) != p.In.size()) return std::format("declares {} inputs, not {}", plan.Inputs, p.In.size());
    if (size_t(plan.Outputs) != p.Want.size()) return std::format("declares {} outputs, not {}", plan.Outputs, p.Want.size());

    std::map<uint32_t, int> const keep;
    auto dsp = MakeExecutor<Backend>(plan, BuildUiTree(prog.Prop.Ui, "probe", keep));
    dsp->Init(44100);

    const int32_t frames = int32_t(p.Want[0].size());
    std::vector<std::vector<double>> in = p.In;
    got.assign(p.Want.size(), std::vector<double>(frames, 0));
    std::vector<const double *> ip;
    std::vector<double *> op;
    ip.reserve(in.size());
    for (std::vector<double> &c : in) ip.push_back(c.data());
    op.reserve(got.size());
    for (std::vector<double> &c : got) op.push_back(c.data());
    dsp->Compute(frames, ip.data(), op.data());
    return "";
}

} // namespace

TEST_CASE_TEMPLATE("executors satisfy Faust semantic rules", Backend, FAUSTLENS_TEST_EXECUTORS) {
    for (const Probe &p : Probes()) {
        INFO(p.Clause);
        std::vector<std::vector<double>> got;
        const std::string why = Run<Backend>(p, got);
        if (p.Reject) {
            const bool rejected = why.find(p.Reject) != std::string::npos;
            if (!rejected) MESSAGE("  ", why.empty() ? std::string("compiled") : why);
            CHECK(rejected);
            continue;
        }
        if (!why.empty()) {
            MESSAGE("  ", why);
            CHECK(why.empty());
            continue;
        }
        bool matched = true;
        for (size_t c = 0; c < p.Want.size(); ++c)
            for (size_t f = 0; f < p.Want[c].size(); ++f)
                if (!Same(got[c][f], p.Want[c][f])) {
                    MESSAGE("  output ", c, " frame ", f, ": ", got[c][f], " where the rule says ", p.Want[c][f]);
                    matched = false;
                }
        CHECK(matched);
    }
}
