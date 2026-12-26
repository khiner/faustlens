#include "conformance/Sweep.h"
#include "runtime/Executors.h"

#include "doctest.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <set>
#include <string>
#include <vector>

using namespace faustlens;
using namespace faustlens::test;

namespace {

// The outputs that a field's signal reaches.
std::set<size_t> OutputsOf(const Planned &p, uint32_t field) {
    std::set<size_t> out;
    const Lowered signals = p.Signals();
    for (size_t o = 0; o < signals.Roots.size(); ++o)
        Reachable(p.Sigs, std::vector<SigId>{signals.Roots[o]}, [&](SigId id) {
            if (id == p.Plan.Fields[field].Sig) out.insert(o);
            return true;
        });
    return out;
}

StateTransfer Match(const Planned &from, const Planned &to) { return MatchState(from.Signals(), to.Signals()); }

std::string Process(const std::string &expression) { return "import(\"stdfaust.lib\");\nprocess = " + expression + ";\n"; }

struct EditCase {
    std::string From, To;
    size_t Kept;
    uint32_t Fresh = 0;
};

void Check(const std::vector<EditCase> &cases) {
    for (const EditCase &edit : cases) {
        INFO(edit.From << "\n  to " << edit.To);
        const Planned from(Process(edit.From)), to(Process(edit.To));
        const StateTransfer transfer = Match(from, to);
        CHECK(transfer.Fields.size() == edit.Kept);
        CHECK(transfer.Fresh == edit.Fresh);
        // A moved part keeps its own delay lengths, so its lines keep their sizes.
        std::set<uint32_t> used;
        for (const FieldTransfer &f : transfer.Fields) {
            CHECK(from.Plan.Fields[f.Old].Extent == to.Plan.Fields[f.New].Extent);
            used.insert(f.Old);
        }
        CHECK(used.size() == transfer.Fields.size());
    }
}

const std::string Low = "fi.lowpass(2,900)", High = "fi.highpass(1,300)", Echo = "ef.echo(1,0.3,0.7)", Reverb = "re.mono_freeverb(0.8,0.5,0.5,23)";

// A program that is playing and an edit of it, before and after the edit takes over its state.
template<class Backend> struct Edited {
    Planned From, To;
    std::unique_ptr<Instance> Playing = MakeExecutor<Backend>(From.Plan, From.Ui), Next = MakeExecutor<Backend>(To.Plan, To.Ui);

    Edited(const std::string &from, const std::string &to) : From(from), To(to) {
        Playing->Init(48000);
        Next->Init(48000);
    }
    StateTransfer Transfer() {
        StateTransfer transfer = Match(From, To);
        TransferState(transfer, *Playing, *Next);
        return transfer;
    }
};

// Compute frames from an impulse.
Samples Strike(Instance &dsp, int32_t frames) {
    std::vector<double> in(frames);
    in[0] = 1;
    return Play(dsp, frames, Samples(dsp.Inputs(), in));
}

} // namespace

TEST_CASE("an unchanged program keeps all of its state exactly") {
    const std::string source = Process(Low + " : " + Reverb);
    const Planned a(source), b("// moved down a line\n" + source);
    const StateTransfer transfer = Match(a, b);
    CHECK(transfer.Fields.size() == 34);
    CHECK(transfer.Fresh == 0);
    for (const FieldTransfer &f : transfer.Fields) {
        CHECK(f.Exact);
        CHECK(f.Old == f.New);
    }
}

TEST_CASE("an edited number keeps all of the state") {
    Check({
        {"fi.lowpass(3,1000)", "fi.lowpass(3,1100)", 3},
        {"os.osc(440)", "os.osc(441)", 2},
        {Reverb, "re.mono_freeverb(0.8,0.5,0.6,23)", 32},
        {"_,_ : re.zita_rev1_stereo(20,200,6000,3,2,48000)", "_,_ : re.zita_rev1_stereo(20,200,6000,3,2.5,48000)", 56},
        {"os.sawtooth(220) : fi.resonlp(800,4,1) : " + Reverb, "os.sawtooth(330) : fi.resonlp(800,4,1) : " + Reverb, 35},
        // Multiplication by one disappears from the graph.
        {"+ ~ (@(4800) : *(0.9))", "+ ~ (@(4800) : *(1.0))", 1},
    });
}

TEST_CASE("state follows a stage that moves, and only new stages start fresh") {
    Check({
        {Echo, Low + " : " + Echo, 1, 2},
        {Echo, Echo + " : " + Low, 1, 2},
        {Low + " : " + Echo, Echo, 1},
        {High + " : " + Low + " : " + Reverb, Low + " : " + Reverb, 34},
        {Low + " : " + Echo, Echo + " : " + Low, 3},
        {Low + " : " + Reverb, Reverb + " : " + Low, 34},
        {Reverb + " : " + Echo, Echo + " : " + Reverb, 33},
        {High + " : " + Reverb + " : " + Echo, Echo + " : " + High + " : " + Reverb, 34},
    });
}

TEST_CASE("changing what a feedback loop contains keeps the rest of the loop") {
    const auto loop = [](const std::string &body) { return "+ ~ (" + body + ")"; };
    Check({
        {loop("@(9000) : *(0.7)"), loop("@(9000) : *(0.7) : ma.tanh"), 1},
        {loop(Reverb + " : *(0.05)"), loop(Reverb + " : *(0.05) : ma.tanh"), 33},
        {loop(Reverb + " : *(0.05) : ma.tanh"), loop(Reverb + " : *(0.05)"), 33},
        {loop(Reverb + " : *(0.05)"), loop(Reverb + " : *(0.05) : " + Low), 33, 2},
        {loop(Reverb + " : *(0.05) : " + Low), loop(Reverb + " : *(0.05)"), 33},
    });
}

TEST_CASE("adding, removing and reordering tracks keeps every other track and the bus") {
    const std::string a = "(os.sawtooth(110) : fi.resonlp(800,4,1))", b = "(os.square(171) : ef.echo(1,0.2,0.5))", c = "(no.noise : fi.resonbp(1500,9,1))",
                      bus = " :> " + Reverb;
    Check({
        {a + "," + b + bus, a + "," + b + "," + c + bus, 40, 3},
        {a + "," + b + bus, c + "," + a + "," + b + bus, 40, 3},
        {a + "," + b + "," + c + bus, b + "," + c + bus, 40},
        {a + "," + b + "," + c + bus, c + "," + a + "," + b + bus, 43},
    });
}

TEST_CASE("similar filters keep their own state when their numbers and lines change") {
    for (const auto &[source, edited] : std::vector<std::pair<std::string, std::string>>{
             {"process = _ <: (+~*(0.5)), (+~*(0.9));", "// a new line\nprocess = _ <: (+~*(0.6)), (+~*(0.95));"},
             {Process("_ <: fi.lowpass(2,500), fi.lowpass(2,5000)"), "// a new line\n" + Process("_ <: fi.lowpass(2,600), fi.lowpass(2,5100)")},
             // One of these filters takes the number that the other had.
             {Process("_ <: fi.lowpass(2,500), fi.lowpass(2,1000)"), Process("_ <: fi.lowpass(2,1000), fi.lowpass(2,2000)")},
         }) {
        INFO(edited);
        const Planned from(source), to(edited);
        const StateTransfer transfer = Match(from, to);
        CHECK(transfer.Fresh == 0);
        for (const FieldTransfer &f : transfer.Fields)
            if (!f.Exact) CHECK(OutputsOf(from, f.Old) == OutputsOf(to, f.New));
    }
}

TEST_CASE("identical filters that stop being identical both continue") {
    // They were one filter, whose state both now start from.
    const Planned from(Process("_ <: fi.lowpass(2,500), fi.lowpass(2,500)")), to(Process("_ <: fi.lowpass(2,500), fi.lowpass(2,700)"));
    const StateTransfer transfer = Match(from, to);
    CHECK(transfer.Fields.size() == 4);
    CHECK(transfer.Fresh == 0);
}

TEST_CASE_TEMPLATE("reordered tracks continue sample for sample", Backend, FAUSTLENS_TEST_EXECUTORS) {
    const std::string a = "(os.sawtooth(110) : fi.resonlp(800,4,1))", b = "(os.square(171) : ef.echo(1,0.02,0.5))", c = "(_ : " + Reverb + ")";
    Edited<Backend> edit(Process(a + "," + b + "," + c), Process(c + "," + a + "," + b));
    Strike(*edit.Playing, 3000);
    edit.Transfer();
    const Samples expected = Play(*edit.Playing, 2000), actual = Play(*edit.Next, 2000);
    CHECK(actual == Samples{expected[2], expected[0], expected[1]});
    CHECK(std::ranges::any_of(actual[0], [](double v) { return v != 0; }));
}

TEST_CASE_TEMPLATE("a lengthened delay keeps the history it had", Backend, FAUSTLENS_TEST_EXECUTORS) {
    Edited<Backend> edit("process = _ @ 8;", "process = _ @ 64;");
    Strike(*edit.Playing, 4);
    const StateTransfer transfer = edit.Transfer();
    CHECK(std::ranges::count_if(transfer.Fields, &FieldTransfer::Exact) == 1);
    CHECK(Play(*edit.Next, 64)[0][60] == 1);
}

TEST_CASE_TEMPLATE("a moved control is not state", Backend, FAUSTLENS_TEST_EXECUTORS) {
    Edited<Backend> edit("process = hslider(\"gain\",0.1,0,1,0.01);", "process = hslider(\"gain\",0.1,0,1,0.01) * 2;");
    edit.Playing->SetControl(edit.Playing->ControlsOfKind(UiKind::HSlider).at(0), 0.75);
    edit.Transfer();
    CHECK(edit.Next->Control(edit.Next->ControlsOfKind(UiKind::HSlider).at(0)) == 0.1);
}

TEST_CASE_TEMPLATE("restored values stay within the bounds that the new program relies on", Backend, FAUSTLENS_TEST_EXECUTORS) {
    // A delayed index is read before the program can wrap it, and its bounds let the compiler omit the table's clamp.
    const auto source = [](int size) { return std::format("process = rdtable({0}, float((+(1) ~ _) - 1), ((+(1) : %({0})) ~ _)');", size); };
    Edited<Backend> edit(source(1000), source(10));
    Play(*edit.Playing, 900);
    const StateTransfer transfer = edit.Transfer();
    REQUIRE(transfer.Fields.size() == 1);
    for (const Scalar v : edit.Next->FieldState(transfer.Fields[0].New)) {
        CHECK(v.I >= 0);
        CHECK(v.I < 10);
    }
    CHECK(std::ranges::all_of(Play(*edit.Next, 20)[0], [](double v) { return v >= 0 && v < 10; }));
}

TEST_CASE_TEMPLATE("an edited waveform keeps its position", Backend, FAUSTLENS_TEST_EXECUTORS) {
    for (const auto &[to, first] : {std::pair{"process = waveform{1,2,3,9,5} : !,_;", 9.0}, {"process = waveform{1,2} : !,_;", 2.0}}) {
        Edited<Backend> edit("process = waveform{1,2,3,4,5} : !,_;", to);
        Play(*edit.Playing, 3);
        edit.Transfer();
        CHECK(Play(*edit.Next, 2)[0][0] == first);
    }
}

TEST_CASE_TEMPLATE("editing an unstable loop recovers from infinite state", Backend, FAUSTLENS_TEST_EXECUTORS) {
    Edited<Backend> edit("process = + ~ *(4);", "process = + ~ *(0.5);");
    REQUIRE_FALSE(std::isfinite(Strike(*edit.Playing, 1000)[0].back()));
    edit.Transfer();
    CHECK(std::isfinite(Strike(*edit.Next, 8)[0].back()));
}
