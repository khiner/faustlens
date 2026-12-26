#include "runtime/Registry.h"

#include <cmath>
#include <span>
#include <stdexcept>

namespace faustlens {

uintptr_t MathAddress(Ext form) {
    const auto unary = [](double (*f)(double)) { return reinterpret_cast<uintptr_t>(f); };
    const auto binary = [](double (*f)(double, double)) { return reinterpret_cast<uintptr_t>(f); };
    switch (form) {
        case Ext::Acos: return unary(std::acos);
        case Ext::Acosh: return unary(std::acosh);
        case Ext::Asin: return unary(std::asin);
        case Ext::Asinh: return unary(std::asinh);
        case Ext::Atan: return unary(std::atan);
        case Ext::Atan2: return binary(std::atan2);
        case Ext::Atanh: return unary(std::atanh);
        case Ext::Cos: return unary(std::cos);
        case Ext::Cosh: return unary(std::cosh);
        case Ext::Exp: return unary(std::exp);
        case Ext::Fmod: return binary(std::fmod);
        case Ext::Log: return unary(std::log);
        case Ext::Log10: return unary(std::log10);
        case Ext::Pow: return binary(std::pow);
        case Ext::Remainder: return binary(std::remainder);
        case Ext::Sin: return unary(std::sin);
        case Ext::Sinh: return unary(std::sinh);
        case Ext::Tan: return unary(std::tan);
        case Ext::Tanh: return unary(std::tanh);
        default: throw std::runtime_error("invalid native math operation");
    }
}

namespace {

// Return int to match the math.lib foreign declaration.
int32_t IsNan(double x) { return std::isnan(x) ? 1 : 0; }
int32_t IsInf(double x) { return std::isinf(x) ? 1 : 0; }

template<class R> R Invoke(const std::vector<Nature> &args, void *fn, std::span<const Scalar> a) {
    switch (args.size()) {
        case 0: return reinterpret_cast<R (*)()>(fn)();
        case 1: return args[0] == Nature::Real ? reinterpret_cast<R (*)(double)>(fn)(a[0].D) : reinterpret_cast<R (*)(int32_t)>(fn)(a[0].I);
        case 2:
            if (args[0] == Nature::Real)
                return args[1] == Nature::Real ? reinterpret_cast<R (*)(double, double)>(fn)(a[0].D, a[1].D) :
                                                 reinterpret_cast<R (*)(double, int32_t)>(fn)(a[0].D, a[1].I);
            return args[1] == Nature::Real ? reinterpret_cast<R (*)(int32_t, double)>(fn)(a[0].I, a[1].D) :
                                             reinterpret_cast<R (*)(int32_t, int32_t)>(fn)(a[0].I, a[1].I);
        default: return R{};
    }
}

} // namespace

void Registry::AddFunction(const std::string &name, Nature result, std::vector<Nature> args, void *fn) {
    Symbols[{ForeignKind::Function, name, result, std::move(args)}] = {.Fn = fn};
}

void Registry::AddVariable(const std::string &name, Nature result, const void *addr) { Symbols[{ForeignKind::Variable, name, result, {}}] = {.Addr = addr}; }

void Registry::AddRuntime(const std::string &name, ForeignKind kind, Nature result, Symbol::Runtime runtime) {
    Symbols[{kind, name, result, {}}] = {.Provides = runtime};
}

const Symbol *Registry::Find(const ForeignDesc &d) const {
    const auto it = Symbols.find(d);
    return it == Symbols.end() ? nullptr : &it->second;
}

std::string Registry::CheckMath(uint64_t required) const {
    if (!required) return {};
    for (const Ext op : BuiltinMath) {
        const uint64_t bit{uint64_t{1} << uint8_t(op)};
        if (!(required & bit)) continue;
        const ForeignDesc desc{ForeignKind::Function, std::string(ExtName(op)), Nature::Real, {Nature::Real}};
        const auto *symbol{Find(desc)};
        if (!symbol || reinterpret_cast<uintptr_t>(symbol->Fn) != MathAddress(op)) return "math binding differs from compiled intrinsic: " + desc.Name;
        required &= ~bit;
    }
    return required ? "invalid compiled math binding requirement" : "";
}

const Registry &Registry::Builtin() {
    static const Registry r = [] {
        Registry b;
        b.AddRuntime("fSamplingFreq", ForeignKind::Constant, Nature::Int, Symbol::Runtime::SampleRate);
        b.AddRuntime("count", ForeignKind::Variable, Nature::Int, Symbol::Runtime::BlockSize);
        const std::vector<Nature> r1{Nature::Real}, r2{Nature::Real, Nature::Real};
        for (const Ext op : BuiltinMath) b.AddFunction(std::string(ExtName(op)), Nature::Real, r1, reinterpret_cast<void *>(MathAddress(op)));
        b.AddFunction("copysign", Nature::Real, r2, reinterpret_cast<void *>(static_cast<double (*)(double, double)>(std::copysign)));
        b.AddFunction("isnan", Nature::Int, r1, reinterpret_cast<void *>(&IsNan));
        b.AddFunction("isinf", Nature::Int, r1, reinterpret_cast<void *>(&IsInf));
        return b;
    }();
    return r;
}

bool CanCall(const ForeignDesc &d, const Symbol &s) {
    if (s.Provides != Symbol::Runtime::None) return true;
    if (d.Kind != ForeignKind::Function) return s.Addr != nullptr;
    return s.Fn != nullptr && d.Args.size() <= 2;
}

Scalar Call(const ForeignDesc &d, const Symbol &s, std::span<const Scalar> a) {
    const bool integer = d.Result == Nature::Int, function = d.Kind == ForeignKind::Function;
    Scalar out{};
    if (integer) out.I = function ? Invoke<int32_t>(d.Args, s.Fn, a) : *static_cast<const int32_t *>(s.Addr);
    else out.D = function ? Invoke<double>(d.Args, s.Fn, a) : *static_cast<const double *>(s.Addr);
    return out;
}

} // namespace faustlens
