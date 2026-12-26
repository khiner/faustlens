#pragma once

#include "runtime/Interp.h"
#include "runtime/Native.h"

#include "doctest.h"

#include <bit>
#include <cmath>
#include <format>
#include <string>
#include <type_traits>
#include <vector>

#if defined(__APPLE__) && defined(__aarch64__)
#define FAUSTLENS_TEST_EXECUTORS faustlens::Interp, faustlens::Native
#else
#define FAUSTLENS_TEST_EXECUTORS faustlens::Interp
#endif

namespace faustlens::test {

template<class Backend> std::unique_ptr<Instance> MakeExecutor(const Plan &p, const UiNode &ui, const Registry &registry = Registry::Builtin()) {
    if constexpr (std::is_same_v<Backend, Interp>) return std::make_unique<Interp>(p, ui, registry);
    else {
        auto native = Native::Compile(p, ui, registry);
        INFO((native ? "native" : native.error()));
        REQUIRE(native.has_value());
        return std::move(*native);
    }
}

// Return whether two samples have equal bits or are both NaN.
inline bool Same(double a, double b) { return (std::isnan(a) && std::isnan(b)) || std::bit_cast<uint64_t>(a) == std::bit_cast<uint64_t>(b); }

using Samples = std::vector<std::vector<double>>; // by channel

// Compute one block and return its outputs. Without inputs the program reads silence.
inline Samples Play(Instance &dsp, int32_t frames, const Samples &in = {}) {
    Samples out(dsp.Outputs(), std::vector<double>(frames));
    std::vector<const double *> ip;
    std::vector<double *> op;
    for (const auto &c : in) ip.push_back(c.data());
    for (auto &c : out) op.push_back(c.data());
    dsp.Compute(frames, in.empty() ? nullptr : ip.data(), op.data());
    return out;
}

} // namespace faustlens::test

template<> struct doctest::StringMaker<faustlens::test::Samples> {
    static String convert(const faustlens::test::Samples &samples) {
        std::string out;
        for (const auto &channel : samples) {
            out += "[ ";
            for (const double v : channel) out += std::format("{} ", v);
            out += "]";
        }
        return out.c_str();
    }
};
