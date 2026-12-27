#include "conformance/Sweep.h"
#include "runtime/Executors.h"
#include "runtime/Float.h"

#include <bit>
#include <cfenv>
#include <cmath>
#include <limits>
#include <thread>

using namespace faustlens;
using namespace faustlens::test;

namespace {

// Run in every rounding mode, with subnormals kept and flushed to zero.
template<class Body> void ForEachEnvironment(Body body) {
    struct Restore {
        fenv_t Saved;
        Restore() { std::fegetenv(&Saved); }
        ~Restore() { std::fesetenv(&Saved); }
    } const restore;
    for (int rounding : {FE_TONEAREST, FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO})
        for (bool flush : {false, true}) {
            std::fesetenv(FE_DFL_ENV);
            if (flush) EnableFlushToZero();
            std::fesetround(rounding);
            INFO(rounding, flush);
            body();
        }
}

template<class R> R ForeignZero() { return R(7); }
template<class R, class A> R ForeignOne(A a) { return R(7 + 3 * double(a)); }
template<class R, class A, class B> R ForeignTwo(A a, B b) { return R(7 + 3 * double(a) + 5 * double(b)); }

#if defined(__APPLE__) && defined(__aarch64__)
// The interpreter and native code for one plan, which must outlive them.
struct Pair {
    std::unique_ptr<Instance> A, B;

    explicit Pair(const Plan &p, const UiNode &ui = {}) : A(MakeExecutor<Interp>(p, ui)), B(MakeExecutor<Native>(p, ui)) {
        Init();
        REQUIRE(A->State.size() == B->State.size());
    }
    explicit Pair(const Planned &f) : Pair(f.Plan, f.Ui) {}

    void Init(double rate = 48000) const {
        A->Init(rate);
        B->Init(rate);
    }

    // Run one block on both, require equal bits in the outputs, the samples around them and the state, and return the outputs.
    Samples Check(int frames, const Samples &in = {}) const {
        const auto run = [&](Instance &dsp) {
            Samples out(dsp.Outputs(), std::vector<double>(std::max(frames, 0) + 2, -7));
            std::vector<const double *> ip;
            std::vector<double *> op;
            for (const auto &c : in) ip.push_back(c.data());
            for (auto &c : out) op.push_back(c.data() + 1);
            dsp.Compute(frames, in.empty() ? nullptr : ip.data(), op.data());
            return out;
        };
        Samples a = run(*A), b = run(*B);
        for (size_t c = 0; c < a.size(); ++c)
            if (!std::ranges::equal(a[c], b[c], Same)) FAIL_CHECK("output ", c, " of ", frames, " frames: ", Samples{a[c]}, " natively ", Samples{b[c]});
        for (size_t k = 0; k < A->State.size(); ++k)
            if (!Same(A->State[k].D, B->State[k].D)) FAIL_CHECK("state ", k, " after ", frames, " frames: ", A->State[k].D, " natively ", B->State[k].D);
        for (auto &c : a) c = {c.begin() + 1, c.end() - 1};
        return a;
    }
};

// Add an instruction and return the register it writes, if any.
Reg Emit(Plan &plan, Op op, std::initializer_list<Reg> args = {}, uint32_t imm = 0, uint8_t form = 0, Nature nature = Nature::Int) {
    const Reg dst = op == Op::StoreField || op == Op::Output || op == Op::GuardBegin || op == Op::GuardEnd ? NoReg : plan.Regs++;
    plan.Band(op == Op::ConstInt ? Band::Init : Band::Sample)
        .push_back({uint8_t(op), form, op == Op::Input ? Nature::Real : nature, dst, imm, 0, uint32_t(plan.Operands.size()), uint32_t(args.size())});
    plan.Operands.insert(plan.Operands.end(), args);
    return dst;
}
Reg Emit(Plan &plan, BinOpCode op, Reg a, Reg b) { return Emit(plan, Op::BinOp, {a, b}, 0, uint8_t(op)); }

double ForeignClobber(double x) {
    asm volatile("mov x0, xzr\nmov x1, xzr\nmov x2, xzr\nmov x3, xzr\n"
                 "mov x4, xzr\nmov x5, xzr\nmov x6, xzr\nmov x7, xzr\n"
                 "mov x8, xzr\nmov x9, xzr\nmov x10, xzr\nmov x11, xzr\n"
                 "mov x12, xzr\nmov x13, #32\nmov x14, xzr\nmov x15, xzr\n"
                 "mov x16, xzr\nmov x17, xzr\n"
                 "movi v0.16b, #0\nmovi v1.16b, #0\nmovi v2.16b, #0\nmovi v3.16b, #0\n"
                 "movi v4.16b, #0\nmovi v5.16b, #0\nmovi v6.16b, #0\nmovi v7.16b, #0\n"
                 "movi v16.16b, #0\nmovi v17.16b, #0\nmovi v18.16b, #0\nmovi v19.16b, #0\n"
                 "movi v20.16b, #0\nmovi v21.16b, #0\nmovi v22.16b, #0\nmovi v23.16b, #0\n"
                 "movi v24.16b, #0\nmovi v25.16b, #0\nmovi v26.16b, #0\nmovi v27.16b, #0\n"
                 "movi v28.16b, #0\nmovi v29.16b, #0\nmovi v30.16b, #0\nmovi v31.16b, #0\n"
                 :
                 :
                 : "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "v0", "v1", "v2", "v3",
                   "v4", "v5", "v6", "v7", "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23", "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31");
    return x + 0.25;
}
#endif

template<class Backend, class R, class... A> void Foreign(void *fn) {
    const auto nature = []<class T>() { return std::is_integral_v<T> ? Nature::Int : Nature::Real; };
    const auto type = [](Nature n) { return n == Nature::Int ? "int" : "float"; };
    const Nature result = nature.template operator()<R>();
    const std::vector<Nature> args{nature.template operator()<A>()...};
    Registry registry;
    registry.AddFunction("probe", result, args, fn);
    std::string signature;
    for (Nature arg : args) signature += std::string(signature.empty() ? "" : ",") + type(arg);
    const std::string source = std::format("process = ffunction({} probe({}), \"math.h\", \"\");", type(result), signature);
    INFO(source);
    Planned f(source);
    auto dsp = MakeExecutor<Backend>(f.Plan, f.Ui, registry);
    dsp->Init(48000);
    const Samples in{{2, -3, 4}, {-1, 5, 6}}, out = Play(*dsp, 3, in);
    for (size_t k = 0; k < 3; ++k) CHECK(out[0][k] == 7 + (args.size() > 0 ? 3 * in[0][k] : 0) + (args.size() > 1 ? 5 * in[1][k] : 0));
}

} // namespace

TEST_CASE_TEMPLATE("table generators restart when constants are recomputed", Backend, FAUSTLENS_TEST_EXECUTORS) {
    Planned f("process(x) = rdtable(4, +(1)~_, int(x)%4), rdtable(4, +(0.5)~_, int(x)%4), +(1)~_;");
    auto dsp = MakeExecutor<Backend>(f.Plan, f.Ui);
    const Samples in{{0, 1, 2, 3}};
    for (int repeat = 0; repeat < 3; ++repeat) {
        dsp->Init(48000);
        CHECK(Play(*dsp, 4, in) == Samples{{1, 2, 3, 4}, {0.5, 1, 1.5, 2}, {1, 2, 3, 4}});
        dsp->Constants(96000);
        CHECK(Play(*dsp, 4, in) == Samples{{1, 2, 3, 4}, {0.5, 1, 1.5, 2}, {5, 6, 7, 8}});
    }
}

TEST_CASE_TEMPLATE("executors share control and lifecycle behavior", Backend, FAUSTLENS_TEST_EXECUTORS) {
    Planned f("process = _ * hslider(\"gain\",0.5,0,1,0.01) : mem;");
    auto dsp = MakeExecutor<Backend>(f.Plan, f.Ui);
    dsp->Init(48000);
    const auto labels = dsp->ControlsOfKind(UiKind::HSlider);
    REQUIRE(labels.size() == 1);
    const Samples in{{1, 2, 3}};
    CHECK(Play(*dsp, 3, in) == Samples{{0, 0.5, 1}});
    dsp->SetControl(labels[0], 0.25);
    dsp->Clear();
    CHECK(dsp->Control(labels[0]) == 0.25);
    CHECK(Play(*dsp, 3, in) == Samples{{0, 0.25, 0.5}});
    dsp->ResetControls();
    CHECK(dsp->Control(labels[0]) == 0.5);
    dsp->Compute(0, nullptr, nullptr);
    CHECK(Play(*dsp, 1) == Samples{{0.75}});
    CHECK(Play(*dsp, 1) == Samples{{0}});
    dsp->Init(96000);
    CHECK(dsp->SampleRate == 96000);
    CHECK(Play(*dsp, 1, in) == Samples{{0}});
}

TEST_CASE_TEMPLATE("a clone continues from the same state and then runs on its own", Backend, FAUSTLENS_TEST_EXECUTORS) {
    Planned f("process = (+(hslider(\"step\",1,0,10,1)) ~ _), rdtable(4, +(1)~_, int(_)%4), (_ : @(3));");
    auto dsp = MakeExecutor<Backend>(f.Plan, f.Ui);
    dsp->Init(96000);
    const auto labels = dsp->ControlsOfKind(UiKind::HSlider);
    REQUIRE(labels.size() == 1);
    dsp->SetControl(labels[0], 2);
    const Samples in{{0, 1, 2, 3}, {5, 6, 7, 8}};
    CHECK(Play(*dsp, 4, in) == Samples{{2, 4, 6, 8}, {1, 2, 3, 4}, {0, 0, 0, 5}});

    auto clone = dsp->Clone();
    CHECK(clone->SampleRate == 96000);
    CHECK(clone->Control(labels[0]) == 2);
    const Samples next{{10, 12, 14, 16}, {1, 2, 3, 4}, {6, 7, 8, 5}};
    CHECK(Play(*clone, 4, in) == next);
    CHECK(Play(*dsp, 4, in) == next);

    clone->SetControl(labels[0], 3);
    CHECK(dsp->Control(labels[0]) == 2);
    CHECK(Play(*clone, 2) == Samples{{19, 22}, {1, 1}, {6, 7}});
    dsp.reset();
    CHECK(Play(*clone, 2) == Samples{{25, 28}, {1, 1}, {8, 0}});
}

TEST_CASE_TEMPLATE("executors expose sample rate and actual block size to every band", Backend, FAUSTLENS_TEST_EXECUTORS) {
    Planned f("process = fconstant(int fSamplingFreq, \"math.h\"), fvariable(int count, \"math.h\");");
    auto dsp = MakeExecutor<Backend>(f.Plan, f.Ui);
    for (int rate : {44100, 96000}) {
        dsp->Init(rate);
        for (int frames : {1, 0, 17, 3}) {
            const Samples out = Play(*dsp, frames);
            CHECK(dsp->Frames == frames);
            CHECK(out == Samples{std::vector<double>(frames, rate), std::vector<double>(frames, frames)});
        }
    }
}

TEST_CASE_TEMPLATE("executors preserve separate rounding of multiply and add", Backend, FAUSTLENS_TEST_EXECUTORS) {
    Planned f("process = (_ * _) - 1.0;");
    auto dsp = MakeExecutor<Backend>(f.Plan, f.Ui);
    dsp->Init(48000);
    CHECK(std::bit_cast<uint64_t>(Play(*dsp, 1, {{1.0 + 0x1p-27}, {1.0 - 0x1p-27}})[0][0]) == uint64_t(0));
}

TEST_CASE_TEMPLATE("executors pass typed foreign arguments and results through the host ABI", Backend, FAUSTLENS_TEST_EXECUTORS) {
    const auto check = []<class R>() {
        Foreign<Backend, R>(reinterpret_cast<void *>(&ForeignZero<R>));
        Foreign<Backend, R, double>(reinterpret_cast<void *>(&ForeignOne<R, double>));
        Foreign<Backend, R, int32_t>(reinterpret_cast<void *>(&ForeignOne<R, int32_t>));
        Foreign<Backend, R, double, double>(reinterpret_cast<void *>(&ForeignTwo<R, double, double>));
        Foreign<Backend, R, double, int32_t>(reinterpret_cast<void *>(&ForeignTwo<R, double, int32_t>));
        Foreign<Backend, R, int32_t, double>(reinterpret_cast<void *>(&ForeignTwo<R, int32_t, double>));
        Foreign<Backend, R, int32_t, int32_t>(reinterpret_cast<void *>(&ForeignTwo<R, int32_t, int32_t>));
    };
    check.template operator()<double>();
    check.template operator()<int32_t>();
}

TEST_CASE_TEMPLATE("executors sample foreign variables once per block and report missing bindings", Backend, FAUSTLENS_TEST_EXECUTORS) {
    Planned f("process = fvariable(float realvar, \"math.h\"), fvariable(int intvar, \"math.h\"), fvariable(float missing, \"math.h\");");
    Registry registry;
    double real = -0.25;
    int32_t integer = -9;
    registry.AddVariable("realvar", Nature::Real, &real);
    registry.AddVariable("intvar", Nature::Int, &integer);
    auto dsp = MakeExecutor<Backend>(f.Plan, f.Ui, registry);
    REQUIRE(dsp->Diagnostics.size() == 1);
    dsp->Init(48000);
    for (int k = 0; k < 3; ++k) {
        CHECK(Play(*dsp, 3) == Samples{std::vector<double>(3, real), std::vector<double>(3, integer), std::vector<double>(3)});
        real += 0.5;
        integer += 4;
    }
}

#if defined(__APPLE__) && defined(__aarch64__)
TEST_CASE("native blocks retain control results across empty blocks and sample calls") {
    for (const char *source :
         {"process(x)=sin(hslider(\"gain\",0.5,0,1,0.01))*x;", "process(x)=par(i,40,sin(hslider(\"gain\",0.5,0,1,0.01)+float(i))*sin(x)+x');",
          "process(x)=select2(1',x,x+sin(hslider(\"gain\",0.5,0,1,0.01)));"}) {
        Planned f(source);
        for (bool samples : {false, true}) {
            auto plan = f.Plan;
            if (!samples) plan.Band(Band::Sample).clear();
            const Pair both(plan, f.Ui);
            const uint32_t gain = both.A->ControlsOfKind(UiKind::HSlider)[0];
            for (int frames : {-3, 0, 1, 3, 0, 17}) {
                INFO(source, " samples=", samples, " frames=", frames);
                for (Instance *dsp : {both.A.get(), both.B.get()}) dsp->SetControl(gain, 0.25 + double(frames & 1) * 0.5);
                both.Check(frames, {std::vector<double>(17, -0.125)});
                for (const Instr &i : plan.Band(Band::Control))
                    if (i.Dst != NoReg && both.A->Registers.Slot[i.Dst] != NoReg) {
                        const uint32_t slot = both.A->Registers.Slot[i.Dst];
                        CHECK(Same(both.A->Values[slot].D, both.B->Values[slot].D));
                    }
            }
        }
    }
}

TEST_CASE("native blocks preserve prior control values through guards and empty loops") {
    enum { Unconditional, Guarded, Looped, ReadBeforeWrite };
    for (Nature type : {Nature::Int, Nature::Real})
        for (int mode : {Unconditional, Guarded, Looped, ReadBeforeWrite})
            for (uint32_t bound : {0u, 2u}) {
                INFO(int(type), mode, bound);
                Plan plan;
                plan.Regs = 4;
                plan.Inputs = 1;
                plan.Outputs = 3;
                plan.Operands = {0, 1, 2, 3};
                plan.Fields.resize(3);
                plan.Fields[0].Nature = Nature::Int;
                plan.Fields[0].Kind = plan.Fields[1].Kind = FieldKind::Widget;
                plan.Fields[1].Nature = plan.Fields[2].Nature = type;
                const uint64_t initial = type == Nature::Int ? 7 : std::bit_cast<uint64_t>(7.0);
                plan.Band(Band::Init) = {
                    {uint8_t(type == Nature::Int ? Op::ConstInt : Op::ConstReal), 0, type, 0, uint32_t(initial), uint32_t(initial >> 32)},
                    {uint8_t(Op::ConstInt), 0, Nature::Int, 2, 9}
                };
                auto &control = plan.Band(Band::Control);
                control.push_back({uint8_t(Op::LoadField), 0, Nature::Int, 1, 0});
                if (mode == Guarded) control.push_back({uint8_t(Op::GuardBegin), 0, Nature::Int, NoReg, 0, 0, 1, 1});
                if (mode == Looped) control.push_back({uint8_t(Op::LoopBegin), 0, Nature::Int, 2, bound});
                if (mode == ReadBeforeWrite) control.push_back({uint8_t(Op::StoreField), 0, type, NoReg, 2, 0, 0, 1});
                control.push_back({uint8_t(Op::LoadField), 0, type, 0, 1});
                if (mode == Guarded) control.push_back({uint8_t(Op::GuardEnd), 0, Nature::Int, NoReg});
                if (mode == Looped) control.push_back({uint8_t(Op::LoopEnd), 0, Nature::Int, NoReg});
                plan.Band(Band::Sample) = {
                    {uint8_t(Op::Input), 0, Nature::Real, 3, 0},
                    {uint8_t(Op::Output), 0, Nature::Real, NoReg, 0, 0, 0, 1},
                    {uint8_t(Op::Output), 0, Nature::Real, NoReg, 1, 0, 2, 1},
                    {uint8_t(Op::Output), 0, Nature::Real, NoReg, 2, 0, 3, 1}
                };
                const Pair both(plan);
                for (bool connected : {true, false})
                    for (int gate : {0, 1, 0})
                        for (int frames : {0, 1, 7, 0}) {
                            both.A->State[0].I = gate;
                            if (type == Nature::Int) both.A->State[1].I += 3;
                            else both.A->State[1].D += 0.25;
                            both.B->State = both.A->State;
                            both.Check(frames, connected ? Samples{{1, 2, 3, 4, 5, 6, 7}} : Samples{});
                            for (size_t k = 0; k < both.A->Values.size(); ++k) CHECK(Same(both.A->Values[k].D, both.B->Values[k].D));
                        }
            }
}

TEST_CASE("native calls preserve live values across caller-saved register clobbers") {
    constexpr Reg count = 40;
    Plan plan;
    plan.Regs = plan.Outputs = 2 * count + 2;
    plan.Fields.resize(1);
    plan.Foreign = {
        {ForeignKind::Function, "clobber", Nature::Real, {Nature::Real}},
        {ForeignKind::Constant, "fSamplingFreq", Nature::Int, {}},
        {ForeignKind::Variable, "count", Nature::Int, {}}
    };
    for (Reg r = 0; r < plan.Regs; ++r) plan.Operands.push_back(r);
    for (Reg r = 0; r < count; ++r) {
        const uint64_t bits = std::bit_cast<uint64_t>(double(r) + 0.5);
        plan.Band(Band::Init).push_back({uint8_t(Op::ConstReal), 0, Nature::Real, r, uint32_t(bits), uint32_t(bits >> 32)});
        plan.Band(Band::Sample).push_back({uint8_t(Op::FFun), 0, Nature::Real, count + r, 0, 0, r, 1});
        plan.Band(Band::Sample).push_back({uint8_t(Op::StoreField), 0, Nature::Real, NoReg, 0, 0, count + r, 1});
    }
    plan.Band(Band::Sample).push_back({uint8_t(Op::FConst), 0, Nature::Int, 2 * count, 1});
    plan.Band(Band::Sample).push_back({uint8_t(Op::FVar), 0, Nature::Int, 2 * count + 1, 2});
    for (Reg r = 0; r < plan.Regs; ++r) plan.Band(Band::Sample).push_back({uint8_t(Op::Output), 0, Nature::Real, NoReg, r, 0, r, 1});
    Registry registry = Registry::Builtin();
    registry.AddFunction("clobber", Nature::Real, {Nature::Real}, reinterpret_cast<void *>(&ForeignClobber));
    auto native = MakeExecutor<Native>(plan, {}, registry);
    native->Init(48000);
    for (int frames : {1, 17, 3}) {
        const Samples output = Play(*native, frames);
        for (int k = 0; k < frames; ++k) {
            for (Reg r = 0; r < 2 * count; ++r) CHECK(output[r][k] == double(r % count) + (r < count ? 0.5 : 0.75));
            CHECK(output[2 * count][k] == 48000);
            CHECK(output[2 * count + 1][k] == frames);
        }
        CHECK(native->State[0].D == count - 0.25);
    }
}

TEST_CASE("native cached math calls preserve block boundaries after volatile register clobbers") {
    Plan plan;
    plan.Regs = 2;
    plan.Outputs = 1;
    plan.Operands = {0, 1};
    plan.Foreign.push_back({ForeignKind::Function, "clobber", Nature::Real, {Nature::Real}});
    plan.Band(Band::Init) = {{uint8_t(Op::ConstReal), 0, Nature::Real, 0, 0, 0x3fe00000}};
    plan.Band(Band::Sample) = {
        {uint8_t(Op::Extended), uint8_t(Ext::Sin), Nature::Real, 1, 0, 0, 0, 1}, {uint8_t(Op::Output), 0, Nature::Real, NoReg, 0, 0, 1, 1}
    };
    auto compiled = arm64::Program::Compile(plan, {});
    REQUIRE(compiled);
    auto decoded = arm64::Program::Decode((*compiled)->Encode());
    REQUIRE(decoded);
    auto program = std::make_shared<arm64::Program>(**decoded);
    for (auto &relocation : program->Relocations)
        if (relocation.Kind == arm64::Binding::Math) {
            relocation.Kind = arm64::Binding::Foreign;
            relocation.Index = 0;
        }
    Registry registry;
    registry.AddFunction("clobber", Nature::Real, {Nature::Real}, reinterpret_cast<void *>(&ForeignClobber));
    auto code = NativeCode::Publish(program, registry);
    REQUIRE(code);
    auto native = Native::Create(*code);
    native->Init(48000);
    std::array<double, 64> output;
    double *channels[] = {output.data()};
    for (int frames : {0, 1, 2, 3, 4, 5, 7, 8, 9, 17, 31, 32, 33}) {
        output.fill(-1);
        native->Compute(frames, nullptr, channels);
        for (size_t k = 0; k < output.size(); ++k) CHECK(output[k] == (k < size_t(frames) ? 0.75 : -1));
    }
}

TEST_CASE("native arithmetic agrees at full precision under repeated blocks and resets") {
    ForEachEnvironment([] {
        const char *sources[] = {
            "process = (_ * 1.0000000000000002) - _;",
            "process = sin(_) + _;",
            "process(x) = sum(i,40,sin(x*float(i+1))/float(i+1));",
            "process(x) = sin(x)+cos(x)+atan(x)+exp(x)+log(x)+log10(x)+tan(x)+acos(x);",
            "process(x) = control(sin(x),x>0) + cos(x);",
            "process(x) = sin(x) + x' + cos(x);",
            "process = _ < _;",
            "process = _ <= _;",
            "process = _ >= _;",
            "process = _ > _;",
            "process = _ == _;",
            "process = _ != _;",
            "process = _ / _;",
            "process = int(_);",
            "process = float(int(_));",
            "process = int(_) / int(_);",
            "process = int(_) % int(_);",
            "process = int(_) << int(_);",
            "process = int(_) >> int(_);",
            "process = _ % _;",
            "process = min(_, _);",
            "process = max(_, _);",
            "process = min(int(_), int(_));",
            "process = max(int(_), int(_));",
            "process = abs(int(_));",
            "process = select2(int(_), _, 0.5);",
            "process = select3(int(_), _, 0.5, -0.5);",
            "process = select2(int(_), int(_), 7);",
            "process = select3(int(_), int(_), 7, -7);",
            "process = pow(_, 0);",
            "process = pow(_, 2);",
            "process = pow(_, 8);",
            "process = pow(_, _);",
            "process = abs(_);",
            "process = acos(_);",
            "process = asin(_);",
            "process = atan(_);",
            "process = ceil(_);",
            "process = cos(_);",
            "process = exp(_);",
            "process = floor(_);",
            "process = log(_);",
            "process = log10(_);",
            "process = rint(_);",
            "process = round(_);",
            "process = sqrt(_);",
            "process = tan(_);",
            "process = atan2(_, _);",
            "process(x,y) = sin(x*y)-y;",
            "process(x,y) = x-sin(x*y);",
            "process(x,y) = atan2(sin(x*y),y);",
            "process(x,y) = atan2(y,sin(x*y));",
            "process(x) = sin(cos(x));",
            "process(x) = s*s with { s=sin(x); };",
            "process(x) = atan2(s,s) with { s=sin(x); };",
            "process(x) = s*s+s with { s=sin(x); };",
            "process(x) = control(sin(x*0.25)*2,x>0);",
            "process = fmod(_, _);",
            "process = remainder(_, _);",
            "process = int(_) * int(_);",
            "process = int(_) + int(_);",
            "process = _ @ 8;",
            "process = _ @ 64;",
            "process = (+ : *(0.9999)) ~ _;",
            "process = prefix(0.25, _);",
            "process = control(_, int(_));",
            "process = _ * hslider(\"gain\",0.37,0,1,0.01);"
        };
        const double values[] = {
            0.,
            -0.,
            1.,
            -1.,
            0.1,
            100000.,
            2147483647.,
            -2147483648.,
            std::numeric_limits<double>::denorm_min(),
            std::numeric_limits<double>::infinity(),
            -std::numeric_limits<double>::infinity(),
            std::numeric_limits<double>::quiet_NaN()
        };
        for (const char *source : sources) {
            INFO(std::string(source));
            Planned f(source);
            const Pair both(f);
            Samples in(2, std::vector<double>(127));
            for (int block = 0; block < 200; ++block) {
                const int n = block % 127 + 1;
                for (int j = 0; j < n; ++j) {
                    in[0][j] = block < 12 ? values[(block + j) % 12] : std::sin(0.01 * (block * 127 + j));
                    in[1][j] = block < 12 ? values[(block + j + 2) % 12] : std::cos(0.02 * (block * 127 + j));
                }
                if (block == 12) both.Init(44100);
                INFO(block);
                both.Check(n, in);
            }
            for (size_t k = 0; k < both.A->State.size(); ++k) CHECK(std::bit_cast<uint64_t>(both.A->State[k]) == std::bit_cast<uint64_t>(both.B->State[k]));
        }
    });
}

TEST_CASE("native constants preserve exact bits across immediate encodings and spills") {
    std::vector<uint64_t> bits{0, 1ull << 63, 1, (1ull << 63) | 1, 0x7ff0000000000000, 0xfff0000000000000, 0x7ff8000000000123};
    for (int exponent = -4; exponent <= 5; ++exponent)
        for (int mantissa = 16; mantissa < 32; ++mantissa)
            for (double sign : {-1., 1.}) {
                const double value = std::ldexp(sign * mantissa / 16, exponent);
                bits.push_back(std::bit_cast<uint64_t>(value));
                bits.push_back(std::bit_cast<uint64_t>(std::nextafter(value, 0.)));
            }
    for (Band band : {Band::Init, Band::Sample}) {
        Plan plan;
        plan.Regs = plan.Outputs = uint32_t(bits.size());
        for (Reg r = 0; r < plan.Regs; ++r) {
            plan.Band(band).push_back({uint8_t(Op::ConstReal), 0, Nature::Real, r, uint32_t(bits[r]), uint32_t(bits[r] >> 32)});
            plan.Operands.push_back(r);
        }
        for (Reg r = 0; r < plan.Regs; ++r) plan.Band(Band::Sample).push_back({uint8_t(Op::Output), 0, Nature::Real, NoReg, r, 0, r, 1});
        auto native = MakeExecutor<Native>(plan, {});
        ForEachEnvironment([&] {
            native->Init(48000);
            const Samples output = Play(*native, 2);
            for (size_t r = 0; r < bits.size(); ++r)
                for (double value : output[r]) CHECK(std::bit_cast<uint64_t>(value) == bits[r]);
        });
    }
}

TEST_CASE("native literal pools preserve short loops and large artifacts") {
    for (Band band : {Band::Control, Band::Sample})
        for (uint32_t count : {1u, 4u, 65530u, 140000u}) {
            Plan plan;
            plan.Regs = 1;
            plan.Operands = {0};
            std::vector<uint64_t> expected;
            for (uint32_t k = 0; k < count; ++k) {
                const uint64_t bits = 0x3fe123456789abcd + k;
                plan.Band(band).push_back({uint8_t(Op::ConstReal), 0, Nature::Real, 0, uint32_t(bits), uint32_t(bits >> 32)});
                if (k % 32768 == 0 || k + 1 == count) {
                    plan.Band(band).push_back({uint8_t(Op::Output), 0, Nature::Real, NoReg, uint32_t(plan.Outputs++), 0, 0, 1});
                    expected.push_back(bits);
                }
            }
            if (band == Band::Control) {
                plan.Band(Band::Sample).push_back({uint8_t(Op::Output), 0, Nature::Real, NoReg, uint32_t(plan.Outputs++), 0, 0, 1});
                expected.push_back(expected.back());
            }
            auto compiled = arm64::Program::Compile(std::move(plan), {});
            REQUIRE(compiled);
            auto decoded = arm64::Program::Decode((*compiled)->Encode());
            REQUIRE(decoded);
            auto code = NativeCode::Publish(*decoded);
            REQUIRE(code);
            auto native = Native::Create(*code);
            native->Init(48000);
            const Samples output = Play(*native, 5);
            for (size_t k = 0; k < output.size(); ++k)
                for (size_t frame = 0; frame < output[k].size(); ++frame)
                    CHECK(std::bit_cast<uint64_t>(output[k][frame]) == (band == Band::Sample || k + 1 == output.size() || !frame ? expected[k] : 0));
        }
}

TEST_CASE("native constant powers preserve aliased and spilled bases") {
    for (Nature type : {Nature::Int, Nature::Real})
        for (Reg count : {1u, 40u})
            for (int exponent : {-2, 0, 1, 2, 3, 8}) {
                INFO(type, count, exponent);
                Plan plan;
                plan.Regs = count + 2;
                plan.Inputs = 1;
                plan.Outputs = count;
                plan.Operands = {0};
                plan.Band(Band::Init) = {{uint8_t(Op::ConstInt), 0, Nature::Int, count + 1, uint32_t(exponent)}};
                plan.Band(Band::Sample).push_back({uint8_t(Op::Input), 0, Nature::Real, 0});
                for (Reg r = 1; r <= count; ++r)
                    plan.Band(Band::Sample).push_back({uint8_t(type == Nature::Int ? Op::IntCast : Op::FloatCast), 0, type, r, 0, 0, 0, 1});
                for (Reg r = 1; r <= count; ++r) {
                    const uint32_t at = uint32_t(plan.Operands.size());
                    plan.Operands.insert(plan.Operands.end(), {r, count + 1});
                    plan.Band(Band::Sample).push_back({uint8_t(Op::Extended), uint8_t(Ext::Pow), type, r, 0, 0, at, 2});
                }
                for (Reg r = 1; r <= count; ++r) plan.Band(Band::Sample).push_back({uint8_t(Op::Output), 0, Nature::Real, NoReg, r - 1, 0, 2 * r - 1, 1});
                Pair(plan).Check(6, {{-2.125, -0.0, 0.125, 1.0000000000000002, 100001., 2147483647.}});
            }
}

TEST_CASE("native scaled integer conversions preserve boundaries and shared products") {
    uint64_t random = 0x923ace847152;
    for (unsigned scale = 1; scale <= 32; ++scale) {
        std::vector<double> input{
            0.,
            -0.,
            std::numeric_limits<double>::denorm_min(),
            -std::numeric_limits<double>::denorm_min(),
            std::numeric_limits<double>::max(),
            -std::numeric_limits<double>::max(),
            std::numeric_limits<double>::infinity(),
            -std::numeric_limits<double>::infinity(),
            std::numeric_limits<double>::quiet_NaN()
        };
        for (double integer : {-2147483649., -2147483648., -1., 0., 1., 2147483647., 2147483648.}) {
            const double boundary = std::ldexp(integer, -int(scale));
            input.insert(input.end(), {std::nextafter(boundary, -INFINITY), boundary, std::nextafter(boundary, INFINITY)});
        }
        for (int k = 0; k < 512; ++k) {
            random = random * 6364136223846793005ull + 1;
            input.push_back(std::bit_cast<double>(random));
        }
        for (bool shared : {false, true}) {
            const std::string source = std::format("process = _ * {}.0 {}", 1ull << scale, shared ? "<: int, _;" : ": int;");
            Planned f(source);
            const Pair both(f);
            ForEachEnvironment([&] {
                INFO(scale, shared);
                both.Init();
                both.Check(int(input.size()), {input});
            });
        }
    }
}

TEST_CASE("native sample loops preserve block boundaries and restored state") {
    for (const char *source :
         {"process(x)=select2(1',x,x+2);", "process(x)=select3(2',x,x+1,x+2);", "process(x)=select2(1'-1,x,x+2);", "process(x)=select2(1',x,sin(x));",
          "process(x)=(waveform{0.1,0.2,0.3,0.4},int(select2(1',x,sin(x)))&3:rdtable);", "process(x)=control(select2(1',x,x+1),int(x)>0);",
          "process(x)=rwtable(16,0,int(x)&15,1,0);", "process=2147483647'+1,(-2147483648)'/(-1)',(-2147483648)'%(-1)',1'/(1-1'),1'%(1-1');",
          "process(x)=int(x)&15,float(15),int(x)/15;", "process(x)=rdtable(4,pow(float(+(1)~_),3),int(x)&3);", "process(x)=par(i,32, x+float(i+1):mem);",
          "process(x)=par(i,32, sin(x+float(i+1)):mem);", "process(x)=x*float(int(hslider(\"k\",3,0,15,1))&15);",
          "import(\"stdfaust.lib\"); process=os.osc(440);"}) {
        INFO(source);
        Planned f(source);
        const Pair both(f);
        for (int32_t seed : {0, -1, INT32_MIN, INT32_MAX}) {
            both.Init();
            for (size_t k = 0; k < f.Plan.Fields.size(); ++k) {
                const auto &field = f.Plan.Fields[k];
                if (field.Kind == FieldKind::Delay || field.Kind == FieldKind::Perm)
                    for (uint32_t j = 0; j < field.Extent; ++j) {
                        auto &value = both.A->State[both.A->FieldAt[k] + j];
                        if (field.Nature == Nature::Int) value.I = seed;
                        else value.D = seed ? 0.125 * double(k + j + 1) : j % 2 ? 0.0 : -0.0;
                    }
            }
            both.B->State = both.A->State;
            for (int frames : {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 17, 1, 0, 64, 65}) {
                INFO(seed, frames);
                std::vector<double> input(size_t(std::max(1, frames)));
                for (int k = 0; k < frames; ++k) input[k] = k % 2 ? -0.25 * k : 0.25 * k;
                both.Check(frames, {input});
            }
        }
    }
}

TEST_CASE("native shared state registers preserve intervening reads and live values") {
    enum { LateRead = 1, LateUse = 2, RepeatedStore = 4, MathCall = 8, RepeatedDefinition = 16 };
    for (Nature type : {Nature::Int, Nature::Real})
        for (uint32_t first = 0; first < 3; ++first)
            for (uint32_t mode = 0; mode < 32; ++mode) {
                INFO(int(type), first, mode);
                Plan plan;
                plan.Inputs = 1;
                plan.Outputs = 3;
                plan.Fields.resize(3);
                for (auto &field : plan.Fields) field.Nature = type;
                const auto emit = [&](Op op, std::initializer_list<Reg> args, uint32_t imm = 0, uint8_t form = 0) {
                    return Emit(plan, op, args, imm, form, op == Op::Extended ? Nature::Real : type);
                };
                Reg input = emit(Op::Input, {});
                if (type == Nature::Int) input = emit(Op::IntCast, {input});
                const Reg earlier = mode & RepeatedDefinition ? emit(Op::BinOp, {input, input}, 0, uint8_t(BinOpCode::Sub)) : NoReg;
                const Reg prior = emit(Op::LoadField, {}, first);
                Reg old = NoReg;
                if (!(mode & LateRead)) old = emit(Op::LoadField, {}, (first + 1) % 3);
                Reg value = emit(Op::BinOp, {prior, input}, 0, uint8_t(BinOpCode::Add));
                if (earlier != NoReg) plan.Band(Band::Sample).back().Dst = value = earlier;
                if (mode & RepeatedStore) emit(Op::StoreField, {input}, first);
                emit(Op::StoreField, {value}, first);
                if (mode & LateRead) old = emit(Op::LoadField, {}, (first + 1) % 3);
                if (!(mode & LateUse)) emit(Op::Output, {old});
                const Reg result = mode & MathCall ? emit(Op::Extended, {value}, 0, uint8_t(Ext::Sin)) : value;
                emit(Op::StoreField, {value}, (first + 1) % 3);
                emit(Op::StoreField, {value}, (first + 2) % 3);
                if (mode & LateUse) emit(Op::Output, {old});
                emit(Op::Output, {result}, 1);
                emit(Op::Output, {prior}, 2);
                const Pair both(plan);
                for (uint32_t k = 0; k < 3; ++k) {
                    if (type == Nature::Int) both.A->State[k].I = INT32_MAX - int32_t(k);
                    else both.A->State[k].D = 0.125 * (k + 1);
                }
                both.B->State = both.A->State;
                for (int frames : {0, 1, 2, 7, 0, 1}) both.Check(frames, {{1, -0.0, -3, 0.25, 7, -2, 0}});
            }
}

TEST_CASE("native channel loops preserve nullable and aliased buffers") {
    enum { Separate, Shared, Offset };
    enum { MissingInputs = 1, MissingOutputs = 2, NullInputs = 4, NullOutputs = 8 };
    for (const char *source :
         {"process=0.5;", "process=_*0.5;", "process=sin(_*3)*0.5;", "process(x,y)=x+y;", "process=+~_;", "process(x,y)=sin(x),cos(y)+x';",
          "process(x,y)=control(x',int(y)>0),y+x;", "process=par(i,5, _ : +(i) : mem);", "process(x)=select2(1',x,x+1);",
          "process(x)=x*fvariable(int count, \"math.h\");", "process=_;"}) {
        INFO(source);
        Planned f(source);
        if (std::string_view(source) == "process=_;") {
            auto &code = f.Plan.Band(Band::Sample);
            Instr input = *std::ranges::find_if(code, [](const Instr &i) { return Op(i.Op) == Op::Input; });
            Instr output = *std::ranges::find_if(code, [](const Instr &i) { return Op(i.Op) == Op::Output; });
            input.Dst = f.Plan.Regs++;
            output.Args = uint32_t(f.Plan.Operands.size());
            f.Plan.Operands.push_back(input.Dst);
            code.insert(code.end(), {input, output});
        }
        const Pair both(f);
        const auto &[a, b] = both;
        const int channels = std::max(a->Inputs(), a->Outputs());
        for (int alias : {Separate, Shared, Offset}) {
            both.Init();
            for (int mode = 0; mode < 16; ++mode)
                for (int frames : {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 15, 16, 17, 31, 32, 33, 63, 64, 65, 1, 0}) {
                    INFO(alias, mode, frames);
                    std::vector<std::vector<double>> av(2 * channels, std::vector<double>(68)), bv;
                    for (size_t c = 0; c < av.size(); ++c)
                        for (size_t k = 0; k < av[c].size(); ++k) av[c][k] = 0.125 * double(int(k % 7) - 3) + 0.0625 * c;
                    bv = av;
                    std::vector<const double *> ai, bi;
                    std::vector<double *> ao, bo;
                    for (int c = 0; c < a->Inputs(); ++c) {
                        const int index = alias ? (c + 1) % channels : c;
                        const bool missing = (mode & MissingInputs) && c % 2 == 0;
                        ai.push_back(missing ? nullptr : av[index].data() + 1);
                        bi.push_back(missing ? nullptr : bv[index].data() + 1);
                    }
                    for (int c = 0; c < a->Outputs(); ++c) {
                        const int index = (alias ? 0 : channels) + c;
                        const bool missing = (mode & MissingOutputs) && c % 2 == 0;
                        ao.push_back(missing ? nullptr : av[index].data() + (alias == Offset ? 2 : 1));
                        bo.push_back(missing ? nullptr : bv[index].data() + (alias == Offset ? 2 : 1));
                    }
                    const auto inputs = bi;
                    const auto outputs = bo;
                    a->Compute(frames, mode & NullInputs ? nullptr : ai.data(), mode & NullOutputs ? nullptr : ao.data());
                    b->Compute(frames, mode & NullInputs ? nullptr : bi.data(), mode & NullOutputs ? nullptr : bo.data());
                    CHECK(bi == inputs);
                    CHECK(bo == outputs);
                    for (size_t c = 0; c < av.size(); ++c)
                        for (size_t k = 0; k < av[c].size(); ++k) CHECK(Same(av[c][k], bv[c][k]));
                    for (size_t k = 0; k < a->State.size(); ++k) CHECK(Same(a->State[k].D, b->State[k].D));
                }
        }
    }
}

TEST_CASE("native repeated sample bodies preserve guarded output") {
    for (uint32_t condition : {0u, 1u}) {
        Planned f("process=1.25;");
        const Reg cond = Emit(f.Plan, Op::ConstInt, {}, condition);
        const Instr guard{uint8_t(Op::GuardBegin), 0, Nature::Int, NoReg, 0, 0, uint32_t(f.Plan.Operands.size()), 1};
        f.Plan.Operands.push_back(cond);
        auto &sample = f.Plan.Band(Band::Sample);
        sample.insert(sample.begin(), guard);
        sample.push_back({uint8_t(Op::GuardEnd)});
        const Pair both(f);
        for (int frames : {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 31, 32, 33, 63, 64, 65}) both.Check(frames);
    }
}

TEST_CASE("native constant integer arithmetic preserves signed results and state") {
    std::vector<uint32_t> constants{0, 1, UINT32_MAX, 3, 4095, 4097, 0x00fff000, 0x01000000, 0x12345678, 0x80000001};
    for (uint32_t shift = 1; shift < 32; ++shift) {
        constants.push_back(1u << shift);
        constants.push_back(0u - (1u << shift));
    }
    std::vector<double> input{INT32_MIN, INT32_MIN + 1, INT32_MAX, -4097, -4096, -33, -17, -3, -1, 0, 1, 3, 17, 33, 4095, 4096};
    uint32_t random = 42;
    for (int k = 0; k < 32; ++k) {
        random = random * 1664525u + 1013904223u;
        input.push_back(std::bit_cast<int32_t>(random));
    }
    const auto check = [&](uint32_t constant, bool logical) {
        for (int mode = 0; mode < (logical ? 1 : 4); ++mode) {
            INFO(constant, mode);
            Plan plan;
            plan.Inputs = 1;
            const auto emit = [&]<class... A>(Op op, std::initializer_list<Reg> args, A... rest) { return Emit(plan, op, args, rest...); };
            Reg source = emit(Op::IntCast, {emit(Op::Input, {})});
            if (mode == 1) source = emit(Op::Extended, {source}, 0, uint8_t(Ext::Abs));
            if (mode == 2) source = emit(Op::BinOp, {source, emit(Op::ConstInt, {}, INT32_MAX)}, 0, uint8_t(BinOpCode::AND));
            const Reg c = emit(Op::ConstInt, {}, constant);
            for (uint8_t op = logical ? uint8_t(BinOpCode::AND) : 0; op < uint8_t(BinOpCode::Count_); ++op)
                for (bool reverse : {false, true}) {
                    const uint32_t channel = plan.Outputs++;
                    Reg x = source;
                    if (mode == 3) {
                        plan.Fields.emplace_back().Nature = Nature::Int;
                        x = emit(Op::LoadField, {}, channel);
                    }
                    // Place division and remainder in the first cached state slots.
                    const uint8_t form = mode == 3 ? (op + uint8_t(BinOpCode::Div)) % uint8_t(BinOpCode::Count_) : op;
                    const Reg result = emit(Op::BinOp, {reverse ? c : x, reverse ? x : c}, 0, form);
                    if (mode == 3) emit(Op::StoreField, {result}, channel);
                    emit(Op::Output, {result}, channel);
                }
            const Pair both(plan);
            for (size_t k = 0; k < both.A->State.size(); ++k) both.A->State[k].I = int32_t(input[k % input.size()]);
            both.B->State = both.A->State;
            for (int frames : {0, 1, int(input.size()), 2}) both.Check(frames, {input});
        }
    };
    for (uint32_t constant : constants) check(constant, false);
    // Cover every 32-bit ARM64 logical immediate pattern.
    for (uint32_t width = 2; width <= 32; width *= 2)
        for (uint32_t ones = 1; ones < width; ++ones) {
            uint32_t mask = (1u << ones) - 1;
            for (uint32_t n = width; n < 32; n *= 2) mask |= mask << n;
            for (uint32_t rotation = 0; rotation < width; ++rotation) check(std::rotr(mask, int(rotation)), true);
        }
}

TEST_CASE("native masked offsets preserve wrapping and intervening definitions") {
    for (uint32_t mask : {1u, 7u, 2047u, uint32_t(INT32_MAX)})
        for (BinOpCode op : {BinOpCode::Add, BinOpCode::Sub})
            for (int mode = 0; mode < 6; ++mode) {
                INFO(mask, int(op), mode);
                Plan plan;
                plan.Inputs = 1;
                const Reg input = Emit(plan, Op::Input), source = Emit(plan, Op::IntCast, {input});
                const Reg m = Emit(plan, Op::ConstInt, {}, mask), amount = Emit(plan, Op::ConstInt, {}, (mask / 2 + 1) - (mode == 5));
                const Reg zero = Emit(plan, Op::ConstInt);
                if (mode == 4) Emit(plan, Op::GuardBegin, {zero});
                const Reg masked = Emit(plan, BinOpCode::AND, source, m);
                if (mode == 4) Emit(plan, Op::GuardEnd);
                if (mode == 2 || mode == 3) {
                    Emit(plan, Op::IntCast, {zero});
                    plan.Band(Band::Sample).back().Dst = mode == 2 ? source : masked;
                }
                const Reg offset = Emit(plan, op, source, amount);
                const Reg result = Emit(plan, BinOpCode::AND, offset, m);
                Emit(plan, Op::Output, {result}, plan.Outputs++);
                Emit(plan, Op::Output, {masked}, plan.Outputs++);
                if (mode == 1) Emit(plan, Op::Output, {offset}, plan.Outputs++);
                const std::vector<double> samples{INT32_MIN, INT32_MIN + 1, -2049, -2048, -1025, -1, 0, 1, 1023, 1024, 2047, 2048, INT32_MAX};
                const Pair both(plan);
                for (int frames : {0, 1, int(samples.size()), 3}) both.Check(frames, {samples});
            }
}

TEST_CASE("native constant specialization preserves guarded and repeated definitions") {
    for (bool repeated : {false, true}) {
        Plan plan;
        plan.Inputs = 2;
        plan.Outputs = 1;
        plan.Regs = 6;
        plan.Operands = {0, 1, 2, 3, 4, 5};
        if (repeated) plan.Band(Band::Init).push_back({uint8_t(Op::ConstInt), 0, Nature::Int, 3, uint32_t(-8)});
        plan.Band(Band::Sample) = {
            {uint8_t(Op::Input), 0, Nature::Real, 0},
            {uint8_t(Op::Input), 0, Nature::Real, 1, 1},
            {uint8_t(Op::IntCast), 0, Nature::Int, 2, 0, 0, 0, 1},
            {uint8_t(Op::IntCast), 0, Nature::Int, 5, 0, 0, 1, 1},
            {uint8_t(Op::GuardBegin), 0, Nature::Int, NoReg, 0, 0, 5, 1},
            {uint8_t(Op::ConstInt), 0, Nature::Int, 3, 4},
            {uint8_t(Op::GuardEnd)},
            {uint8_t(Op::BinOp), uint8_t(BinOpCode::Rem), Nature::Int, 4, 0, 0, 2, 2},
            {uint8_t(Op::Output), 0, Nature::Int, NoReg, 0, 0, 4, 1}
        };
        CHECK(Pair(plan).Check(4, {{-5, INT32_MIN, 17, -5}, {0, 0, 1, 0}})[0][0] == -5);
    }
}

TEST_CASE("native table indexing preserves bounds and integer wrapping") {
    for (const char *index :
         {"int(x)",
          "int(x)&15",
          "int(x)&31",
          "int(x)&-2",
          "max(0,min(15,int(x)))",
          "min(15,int(x))",
          "max(0,int(x))",
          "(int(x)&15)+2147483647",
          "abs(int(x))%16",
          "abs(int(x))%-16",
          "abs(int(x))%3",
          "int(x)%16",
          "int(x)%-16",
          "(int(x)&255)/16",
          "abs(int(x))/134217728",
          "int(x)/-1",
          "int(x)/-2147483648",
          "control(abs(int(x)),int(x)>0)%16",
          "int(x)<0",
          "select2(int(x),int(x)&15,int(x)&7)",
          "select3(int(x),int(x)&15,int(x)&7,-1)",
          "control(int(x)&15,int(x)>0)"})
        for (const char *body :
             {"(waveform{1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16},index(x):rdtable)", "rwtable(16,0.0,index(x),x,index(x))",
              "rwtable(16,0,index(x),int(x),index(x))"}) {
            const std::string source = std::format("index(x)={}; process(x)={};", index, body);
            INFO(source);
            Planned f(source);
            const Pair both(f);
            for (int repeat = 0; repeat < 2; ++repeat) {
                both.Init();
                for (double value :
                     {0., -1., 1., 2.75, -16., 15., 16., 31., 32., 2147483647., -2147483648., 2147483648., -2147483649., double(INFINITY), -double(INFINITY),
                      double(NAN)}) {
                    INFO(value);
                    both.Check(1, {{value}});
                }
            }
        }
}

TEST_CASE("native field bounds normalize zero extents") {
    Planned f("process(x)=rwtable(2,0.0,int(x),x,0);");
    REQUIRE(f.Plan.Fields.size() == 1);
    f.Plan.Fields[0].Extent = 0;
    // The second field detects writes past the normalized slot.
    f.Plan.Fields.emplace_back();
    const Pair both(f);
    CHECK(both.Check(1, {{1}}) == Samples{{1}});
    CHECK(both.B->State[1].D == 0);
}

TEST_CASE("native field addressing preserves tables and delays across offset boundaries") {
    for (bool integer : {false, true})
        for (uint32_t offset : {496u, 504u, 512u, 4088u, 4096u, 16376u, 16384u, 32760u, 32768u, 0xfffff8u, 0x1000000u, 0x1000008u}) {
            INFO(integer, offset);
            const std::string source = std::format(
                "process(x)=rwtable(4,{},int(x),{},int(x)),rwtable(4,{},int(x),{},3),({})',({}+1)';", integer ? "0" : "0.0", integer ? "int(x)" : "x",
                integer ? "0" : "0.0", integer ? "int(x)" : "x", integer ? "int(x)" : "x", integer ? "int(x)" : "x"
            );
            Planned f(source);
            Field padding;
            padding.Extent = offset / 8;
            f.Plan.Fields.insert(f.Plan.Fields.begin(), padding);
            f.Plan.Fields.emplace_back();
            for (auto &band : f.Plan.Bands)
                for (auto &i : band)
                    if (Op(i.Op) == Op::LoadField || Op(i.Op) == Op::StoreField) ++i.Imm;
            const Pair both(f);
            for (Instance *dsp : {both.A.get(), both.B.get()}) dsp->State[offset / 8 - 1].D = dsp->State.back().D = 19;
            for (int frames : {0, 1, 7, 0}) both.Check(frames, {{-1, 0, 1.25, 2.75, 3, 4, 65536}});
        }
}

TEST_CASE("native indexed stores preserve spilled integer conversions") {
    Plan plan;
    plan.Inputs = 1;
    plan.Regs = 34;
    plan.Fields.resize(3);
    plan.Fields[0].Extent = 5000;
    plan.Fields[1].Extent = 16;
    plan.Fields[2].Extent = 32;
    plan.Operands = {0};
    auto &sample = plan.Band(Band::Sample);
    sample.push_back({uint8_t(Op::Input), 0, Nature::Real, 0});
    sample.push_back({uint8_t(Op::IntCast), 0, Nature::Int, 1, 0, 0, 0, 1});
    for (Reg r = 2; r < plan.Regs; ++r) {
        plan.Band(Band::Init).push_back({uint8_t(Op::ConstInt), 0, Nature::Int, r, r - 2});
        sample.push_back({uint8_t(Op::StoreField), 0, Nature::Real, NoReg, 1, 0, uint32_t(plan.Operands.size()), 2});
        plan.Operands.insert(plan.Operands.end(), {1, r});
    }
    const Pair both(plan);
    for (double input : {-1., 0., 7., 15., 16., 2147483647., -2147483648., double(INFINITY), double(NAN)}) {
        INFO(input);
        both.Check(1, {{input}});
    }
}

TEST_CASE("native storage forwarding preserves field conversion") {
    Planned f("process = rwtable(4, 0.0, 0, _, 0);");
    for (auto &field : f.Plan.Fields) field.Nature = Nature::Int;
    for (auto &band : f.Plan.Bands)
        for (auto &i : band)
            if (Op(i.Op) == Op::LoadField) i.Nature = Nature::Int;
    auto dsp = MakeExecutor<Native>(f.Plan, f.Ui);
    dsp->Init(48000);
    CHECK(Play(*dsp, 3, {{1.75, -2.75, 3.5}}) == Samples{{1, -2, 3}});
}

TEST_CASE("native loop allocation retains values defined before a loop") {
    Planned f("process = rdtable(8, atan(2.0 + float(+(1) ~ _)) + sin(3.0 + float(+(1) ~ _)), 7);");
    auto &init = f.Plan.Bands[0];
    const auto constant = std::ranges::find_if(init, [](const Instr &i) { return Op(i.Op) == Op::ConstReal && RealOf(i.Imm, i.Aux) == 2.0; });
    REQUIRE(constant != init.end());
    const Instr moved = *constant;
    init.erase(constant);
    init.insert(init.begin(), moved);
    Pair(f).Check(3);
}

TEST_CASE("native publication preserves code executing on another thread") {
    Planned f("process = _ * 0.5;");
    auto running = MakeExecutor<Native>(f.Plan, f.Ui);
    running->Init(48000);
    std::atomic<bool> valid = true;
    std::atomic<uint64_t> blocks = 0;
    std::jthread execution([&](std::stop_token stop) {
        double input[32], output[32];
        std::fill_n(input, 32, 1.0);
        const double *ip[] = {input};
        double *op[] = {output};
        while (!stop.stop_requested()) {
            running->Compute(32, ip, op);
            for (double value : output)
                if (value != 0.5) valid.store(false);
            blocks.fetch_add(1);
        }
    });
    while (blocks.load() == 0) std::this_thread::yield();
    for (int i = 0; i < 128; ++i) {
        auto replacement = MakeExecutor<Native>(f.Plan, f.Ui);
        replacement->Init(48000);
        double input = 2, output = 0;
        const double *ip[] = {&input};
        double *op[] = {&output};
        replacement->Compute(1, ip, op);
        REQUIRE(output == 1);
    }
    execution.request_stop();
    execution.join();
    CHECK(valid.load());
    CHECK(blocks.load() > 0);
}

TEST_CASE("unsupported native instructions produce a diagnostic") {
    Planned f("process = +;");
    const auto add = std::ranges::find(f.Plan.Bands[2], uint8_t(Op::BinOp), &Instr::Op);
    REQUIRE(add != f.Plan.Bands[2].end());
    add->Form = uint8_t(BinOpCode::Count_);
    const auto code = Native::Compile(f.Plan, f.Ui);
    REQUIRE_FALSE(code);
    CHECK(code.error().find("does not support") != std::string::npos);
}
#endif
