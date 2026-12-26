// Test the graph passes shared with the reference compiler: intervals, table guards, recursive groups, and constant propagation.
// Expected bounds are the reference compiler's.
#include "conformance/Sweep.h"
#include "signal/Simplify.h"
#include "signal/Type.h"
#include "unit/Ui.h"

#include "doctest.h"

#include <limits>
#include <string>
#include <vector>

using namespace faustlens;
using namespace faustlens::test;

namespace {

constexpr double Inf = std::numeric_limits<double>::infinity();

struct Compiled : Program {
    std::vector<Interval> Iv;

    explicit Compiled(const std::string &body) : Program("/normalize.dsp", "process = " + body + ";") {
        REQUIRE(Ok);
        Iv = Types.Intervals(Outs);
    }

    Interval Bounds(size_t output = 0) const { return Iv[Outs[output]]; }

    size_t Count(SigKind kind, std::span<const SigId> roots) const {
        size_t n = 0;
        Reachable(Sigs, roots, [&](SigId id) {
            n += Sigs.KindOf(id) == kind;
            return true;
        });
        return n;
    }
    size_t Count(SigKind kind) const { return Count(kind, Outs); }

    // Whether the table read at this output clamps its index.
    bool Guarded(size_t output) const {
        const SigId read = Outs[output];
        REQUIRE(Sigs.KindOf(read) == SigKind::RDTbl);
        const SigId index = Sigs.Child(read, 1);
        return Sigs.KindOf(index) == SigKind::Extended && Ext(Sigs.Get(index).Form) == Ext::Max;
    }
};

void CheckBounds(const Interval &got, double lo, double hi) {
    CHECK(got.Lo == lo);
    CHECK(got.Hi == hi);
}

} // namespace

TEST_CASE("an audio input is unbounded and a soundfile sample is not") {
    CheckBounds(Compiled("_").Bounds(), -Inf, Inf);
    CheckBounds(Compiled("_ : abs").Bounds(), 0, Inf);
    CheckBounds(Compiled("0, 0 : soundfile(\"s\", 1) : !, !, _").Bounds(), -1, 1);
}

TEST_CASE("an integer counter covers int32 once it can wrap, and a real accumulator keeps its rate") {
    const double int_min = -2147483648.0, int_max = 2147483647.0;
    CheckBounds(Compiled("+(1) ~ _").Bounds(), int_min, int_max);
    // The counter can be negative after wrapping, so its modulo can be negative.
    CheckBounds(Compiled("(+(1) ~ _) % 8").Bounds(), -7, 7);
    // The upper bound is 4.5 after eight rounds, then grows by 0.5 per sample over the 2^31-sample horizon.
    CheckBounds(Compiled("+(0.5) ~ _").Bounds(), 0, 4.5 + 0.5 * 2147483648.0);
}

TEST_CASE("a contracting loop keeps a certified bound and a clamped loop its clamp") {
    const Interval contracting = Compiled("hslider(\"x\", 0, 0, 1, 0.1) : + ~ *(0.5)").Bounds();
    CHECK(contracting.Lo == 0);
    // The certified seed 2^30 after three narrowing rounds of y = x + y/2.
    CHECK(contracting.Hi == 67108864.0 + 1.875);
    CheckBounds(Compiled("hslider(\"y\", 0, -1, 1, 0.1) : (+ : max(-4) : min(4)) ~ _").Bounds(), -4, 4);
    // With an unbounded input the same loop is unbounded.
    CheckBounds(Compiled("+ ~ *(0.5)").Bounds(), -Inf, Inf);
}

TEST_CASE("integer subtraction, negation and shifts wrap in their bounds") {
    const double int_min = -2147483648.0, int_max = 2147483647.0;
    CheckBounds(Compiled("int(_) - int(_)").Bounds(), int_min, int_max);
    CheckBounds(Compiled("0 - int(_)").Bounds(), int_min, int_max);
    CheckBounds(Compiled("(int(_) & 7) << 2").Bounds(), 0, 28);
    CheckBounds(Compiled("(int(_) & 7) - 9").Bounds(), -9, -2);
    CheckBounds(Compiled("abs(int(_))").Bounds(), int_min, int_max);
    CheckBounds(Compiled("remainder(_, 4)").Bounds(), -2, 2);
}

TEST_CASE("a table index keeps its guard when a float feeds it") {
    const std::string table = "rdtable(waveform{10,20,30,40}, ";
    // A control converted to an integer is a stored value, and integer arithmetic is exact.
    CHECK(!Compiled(table + "int(hslider(\"i\", 0, 0, 3, 1)))").Guarded(0));
    CHECK(!Compiled(table + "int(hslider(\"i\", 0, 0, 3, 1)) & 3)").Guarded(0));
    // A float computation can round past its proven range before the conversion.
    CHECK(Compiled(table + "int(hslider(\"j\", 0, 0, 2, 1) * 1.5))").Guarded(0));
    CHECK(Compiled(table + "int(min(3, max(0, _))))").Guarded(0));
    // A wrapping counter can be negative after %, and is never negative after a mask.
    CHECK(Compiled(table + "(+(1) ~ _) % 4)").Guarded(0));
    CHECK(!Compiled(table + "(+(1) ~ _) & 3)").Guarded(0));
}

TEST_CASE("normalizing a guarded table index again changes nothing") {
    Compiled p("rdtable(waveform{10,20,30,40}, int(min(3, max(0, _))))");
    CHECK(Normalize(p.Sigs, p.Types, p.Outs, true) == p.Outs);
}

TEST_CASE("recursive groups follow the real recursion structure") {
    // A comb whose delayed sum is its only state is one group.
    CHECK(Compiled("(+ : @(5)) ~ *(0.5)").Count(SigKind::Rec) == 1);
    // The comb member only delays a sum, so it is replaced by delayed reads of that sum in the feedback filter.
    Compiled comb("(+ : @(2)) ~ (*(0.5) : (+ ~ *(0.5)))");
    CHECK(comb.Count(SigKind::Rec) == 1);
    CHECK(comb.Lower().has_value());
    // Independent definitions written in one letrec become separate groups.
    Compiled split("(x, y) letrec { 'x = x + 1; 'y = y * 0.5 + 1; }");
    CHECK(split.Count(SigKind::Rec) == 2);
    for (const SigId out : split.Outs) REQUIRE(split.Sigs.KindOf(out) == SigKind::Delay);
    CHECK(split.Sigs.Child(split.Sigs.Child(split.Outs[0], 0), 0) != split.Sigs.Child(split.Sigs.Child(split.Outs[1], 0), 0));
    // A definition that reads no recursion is not a group at all.
    CHECK(Compiled("a letrec { 'a = 2; }").Count(SigKind::Rec) == 0);
    // Two equal filters are one group.
    Compiled twin("_ <: (+ ~ *(0.5)), (+ ~ *(0.5))");
    CHECK(twin.Outs[0] == twin.Outs[1]);
}

TEST_CASE("a value with one possible outcome becomes a constant before lowering") {
    Compiled p("_ * hslider(\"a\", 3, 3, 3, 1), hslider(\"b\", 0, 0, 1, 0.1)");
    // The normalized graph contains the control, as the reference dumps do.
    CHECK(p.Count(SigKind::HSlider) == 2);
    CHECK(p.Count(SigKind::HSlider, p.Lowered()) == 1);
    const UiNode ui = p.Ui();
    CHECK(Widget(ui, "a") == nullptr);
    CHECK(Widget(ui, "b") != nullptr);
    // Roots without a single-valued node are returned unchanged.
    Compiled plain("_ * hslider(\"b\", 0, 0, 1, 0.1)");
    CHECK(plain.Lowered() == plain.Outs);
}

TEST_CASE("constant propagation keeps a bargraph that an attach displays") {
    Compiled p("attach(hslider(\"a\", 2, 2, 2, 1), _ : hbargraph(\"m\", 0, 1))");
    const UiNode ui = p.Ui();
    CHECK(Widget(ui, "m") != nullptr);
    CHECK(Widget(ui, "a") == nullptr);
    CHECK(p.Count(SigKind::HBargraph, p.Lowered()) == 1);
}

TEST_CASE("a delay whose amount is decided returns to its normal form") {
    // The zero delay is removed and the two delays become one.
    Compiled p("_ @ hslider(\"c\", 0, 0, 0, 1) : @(2)");
    const SigId out = p.Lowered()[0];
    REQUIRE(p.Sigs.KindOf(out) == SigKind::Delay);
    CHECK(p.Sigs.KindOf(p.Sigs.Child(out, 0)) == SigKind::Input);
    CHECK(p.Sigs.IntValue(p.Sigs.Child(out, 1)) == 2);
}

TEST_CASE("a subtraction from zero simplifies through its negation") {
    Compiled p("0 - (0 - _)");
    CHECK(p.Sigs.KindOf(p.Outs[0]) == SigKind::Input);
}
