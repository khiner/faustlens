// What operators compute, both when folding constants and at run time.
#pragma once

#include "signal/Signal.h"

#include <algorithm>
#include <cmath>

namespace faustlens {

inline int32_t IntegerBinary(BinOpCode op, int32_t x, int32_t y) {
    switch (op) {
        case BinOpCode::Add: return IntOf(uint32_t(x) + uint32_t(y));
        case BinOpCode::Sub: return IntOf(uint32_t(x) - uint32_t(y));
        case BinOpCode::Mul: return IntOf(uint32_t(x) * uint32_t(y));
        // Match ARM64 division by zero and signed overflow.
        case BinOpCode::Div: return y == 0 ? 0 : (y == -1 ? IntOf(-uint32_t(x)) : x / y);
        case BinOpCode::Rem: return y == 0 ? x : (y == -1 ? 0 : x % y);
        case BinOpCode::LeftShift: return IntOf(uint32_t(x) << (uint32_t(y) & 31));
        case BinOpCode::RightShift: return x >> (uint32_t(y) & 31);
        case BinOpCode::LRightShift: return IntOf(uint32_t(x) >> (uint32_t(y) & 31));
        case BinOpCode::GT: return x > y;
        case BinOpCode::LT: return x < y;
        case BinOpCode::GE: return x >= y;
        case BinOpCode::LE: return x <= y;
        case BinOpCode::EQ: return x == y;
        case BinOpCode::NE: return x != y;
        case BinOpCode::AND: return x & y;
        case BinOpCode::OR: return x | y;
        case BinOpCode::XOR: return x ^ y;
        default: return 0;
    }
}

// Unary functions ignore y.
inline double RealFunction(Ext e, double x, double y) {
    switch (e) {
        case Ext::Abs: return std::fabs(x);
        case Ext::Acos: return std::acos(x);
        case Ext::Acosh: return std::acosh(x);
        case Ext::Asin: return std::asin(x);
        case Ext::Asinh: return std::asinh(x);
        case Ext::Atan: return std::atan(x);
        case Ext::Atan2: return std::atan2(x, y);
        case Ext::Atanh: return std::atanh(x);
        case Ext::Ceil: return std::ceil(x);
        case Ext::Cos: return std::cos(x);
        case Ext::Cosh: return std::cosh(x);
        case Ext::Exp: return std::exp(x);
        case Ext::Floor: return std::floor(x);
        case Ext::Fmod: return std::fmod(x, y);
        case Ext::Log: return std::log(x);
        case Ext::Log10: return std::log10(x);
        case Ext::Max: return std::max(x, y);
        case Ext::Min: return std::min(x, y);
        case Ext::Pow: return std::pow(x, y);
        case Ext::Remainder: return std::remainder(x, y);
        case Ext::Rint: return std::rint(x);
        case Ext::Round: return std::round(x);
        case Ext::Sin: return std::sin(x);
        case Ext::Sinh: return std::sinh(x);
        case Ext::Sqrt: return std::sqrt(x);
        case Ext::Tan: return std::tan(x);
        case Ext::Tanh: return std::tanh(x);
        default: return 0;
    }
}

} // namespace faustlens
