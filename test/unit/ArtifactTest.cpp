#include "conformance/Sweep.h"
#include "runtime/Executors.h"

using namespace faustlens;
using namespace faustlens::test;

namespace {
std::shared_ptr<const arm64::Program> Compile(const char *source) {
    Planned planned(source);
    auto program = arm64::Program::Compile(std::move(planned.Plan), planned.Ui);
    REQUIRE(program);
    return *program;
}
} // namespace

TEST_CASE("ARM64 artifacts preserve metadata and reject damaged files") {
    auto program = Compile("process = _ * hslider(\"gain[unit:dB]\",0.5,0,1,0.01) : mem;");
    const auto bytes = program->Encode();
    auto decoded = arm64::Program::Decode(bytes);
    REQUIRE(decoded);
    CHECK((*decoded)->Encode() == bytes);
    CHECK((*decoded)->Layout.FieldAt == program->Layout.FieldAt);
    CHECK((*decoded)->Layout.Registers.Persistent == program->Layout.Registers.Persistent);
    for (size_t size = 0; size < bytes.size(); ++size) CHECK_FALSE(arm64::Program::Decode(std::span(bytes).first(size)));
    auto corrupt = bytes;
    corrupt[8] = 0xff;
    CHECK_FALSE(arm64::Program::Decode(corrupt));
    corrupt = bytes;
    corrupt.push_back(0);
    CHECK_FALSE(arm64::Program::Decode(corrupt));
}

TEST_CASE("ARM64 artifact relocation ranges are validated before publication") {
    const auto program = Compile("process = sin(_) + fvariable(float host, \"host.h\");");
    REQUIRE_FALSE(program->Relocations.empty());
    for (size_t k = 0; k < program->Relocations.size(); ++k) {
        auto broken = *program;
        broken.Relocations[k].Word = UINT32_MAX;
        CHECK_FALSE(arm64::Program::Decode(broken.Encode()));
        broken = *program;
        broken.Relocations[k].End = 0;
        CHECK_FALSE(arm64::Program::Decode(broken.Encode()));
    }
    auto broken = *program;
    broken.Entries[0] = uint32_t(broken.Words.size());
    CHECK_FALSE(arm64::Program::Decode(broken.Encode()));
}

TEST_CASE("ARM64 compilation stores layout without allocating delay state") {
    const auto program = Compile("process = _ @ 100000000;");
    CHECK(program->Layout.StateSize >= 100000000);
    CHECK(program->Encode().size() < 16384);
}

#if defined(__APPLE__) && defined(__aarch64__)
TEST_CASE("native instances share code and retain independent state and controls") {
    auto program = Compile("process = _ * hslider(\"gain\",0.5,0,1,0.01) : mem;");
    auto published = NativeCode::Publish(program);
    REQUIRE(published);
    std::weak_ptr<const NativeCode> lifetime = *published;
    auto first = Native::Create(*published), second = Native::Create(*published);
    CHECK(&first->CompiledCode() == &second->CompiledCode());
    CHECK(&first->Registers == &program->Layout.Registers);
    CHECK(&first->FieldAt == &second->FieldAt);
    published->reset();
    program.reset();
    first->Init(48000);
    second->Init(96000);
    first->SetControl(first->ControlsOfKind(UiKind::HSlider)[0], 0.25);
    CHECK(Play(*first, 3, {{1, 2, 3}}) == Samples{{0, 0.25, 0.5}});
    CHECK(Play(*second, 3, {{1, 2, 3}}) == Samples{{0, 0.5, 1}});
    first.reset();
    CHECK_FALSE(lifetime.expired());
    CHECK(Play(*second, 1) == Samples{{1.5}});
    second.reset();
    CHECK(lifetime.expired());
}

TEST_CASE("one artifact binds independently to each host registry") {
    auto program = Compile("process = fvariable(float host, \"host.h\"), fconstant(int fSamplingFreq, \"math.h\");");
    const auto bytes = program->Encode();
    auto decoded = arm64::Program::Decode(bytes);
    REQUIRE(decoded);
    double value = 0.25;
    Registry registry = Registry::Builtin();
    registry.AddVariable("host", Nature::Real, &value);
    auto bound = NativeCode::Publish(*decoded, registry), missing = NativeCode::Publish(*decoded);
    REQUIRE(bound);
    REQUIRE(missing);
    auto first = Native::Create(*bound), second = Native::Create(*missing);
    CHECK(first->Diagnostics.empty());
    CHECK(second->Diagnostics.size() == 1);
    first->Init(48000);
    second->Init(96000);
    CHECK(Play(*first, 1) == Samples{{0.25}, {48000}});
    CHECK(Play(*second, 1) == Samples{{0}, {96000}});
    value = 0.75;
    CHECK(Play(*first, 1) == Samples{{0.75}, {48000}});
    CHECK((*decoded)->Encode() == bytes);
}
#endif
