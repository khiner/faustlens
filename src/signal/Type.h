// Infer the nature, variability and interval of signals.
#pragma once

#include "signal/Interval.h"
#include "signal/Signal.h"

#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

namespace faustlens {

enum class Nature : uint8_t { Int, Real };

// Reference values leave a gap at 2 so bitwise OR implements the variability join.
enum class Variability : uint8_t { Konst = 0, Block = 1, Samp = 3 };

constexpr Nature Join(Nature a, Nature b) { return Nature(uint8_t(a) | uint8_t(b)); }
constexpr Variability Join(Variability a, Variability b) { return Variability(uint8_t(a) | uint8_t(b)); }

// Whether the result is an integer when every argument is. Other extended functions return reals.
bool KeepsNature(Ext);

// Bounds affine in time: lo(t) = A0 + A1*t and hi(t) = B0 + B1*t for t in [0, 2^31] samples.
// With a rate, an accumulator's bound reaches a fixed point instead of widening to infinity.
struct AffineBounds {
    double A0 = std::numeric_limits<double>::quiet_NaN(), A1 = 0;
    double B0 = std::numeric_limits<double>::quiet_NaN(), B1 = 0;
    int Lsb = 0;

    bool IsEmpty() const { return std::isnan(A0) || std::isnan(B0); }
    bool IsConst() const { return A1 == 0 && B1 == 0; }
    double Lo(double t) const { return A1 == 0 ? A0 : A0 + A1 * t; }
    double Hi(double t) const { return B1 == 0 ? B0 : B0 + B1 * t; }
};

// The types of the nodes that passes have asked about, by node id.
// A node never changes and its types depend only on the nodes it reaches, so each is inferred once.
// A query infers the nodes reachable from roots that no earlier query reached, and returns every type known so far.
// The result is valid until the next query of the same kind. Types of other nodes are unspecified.
struct Types {
    explicit Types(const Signals &s) : S(s) {}

    const std::vector<Nature> &Natures(std::span<const SigId> roots);
    const std::vector<Variability> &Variabilities(std::span<const SigId> roots);
    const std::vector<Interval> &Intervals(std::span<const SigId> roots);

private:
    template<class T> struct Table {
        std::vector<T> Of;
        std::vector<uint8_t> Known;
        // Return the nodes that become known, in id order.
        std::vector<SigId> Extend(const Signals &, std::span<const SigId> roots);
    };

    const Signals &S;
    Table<Nature> NatureTable;
    Table<Variability> VariabilityTable;
    Table<Interval> IntervalTable;
    // The bounds that intervals enclose, and those of each group's branches from FirstRow.
    std::vector<AffineBounds> Bounds, Rows;
    std::vector<uint32_t> FirstRow;
};

} // namespace faustlens
