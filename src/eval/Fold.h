#pragma once

#include <cstdint>

namespace faustlens {

// Saturate double-to-int conversions and map NaN to zero.
int32_t ToInt(double);

struct Num {
    bool IsInt = true;
    int32_t I = 0;
    double D = 0;

    double AsDouble() const { return IsInt ? double(I) : D; }
    int32_t AsInt() const { return IsInt ? I : ToInt(D); }
    static Num Int(int32_t v) { return {true, v, 0}; }
    static Num Real(double v) { return {false, 0, v}; }
};

} // namespace faustlens
