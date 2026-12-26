// Time rebuilding a whole DAW-style project after changing one number, and the audio load it plays at.
#include "Bench.h"
#include "CompileThread.h"
#include "runtime/Migrate.h"
#include "runtime/Native.h"
#include "signal/Graph.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <format>
#include <iostream>
#include <string>
#include <vector>

using namespace faustlens;

namespace {

// Each track is separate source text with its own constants and controls, so tracks share only library code.
struct Track {
    std::string Name;
    double Scale; // detunes the track's constants
    int Index, Offset; // Offset is added to one frequency

    std::string Slider(std::string_view label, double init, double lo, double hi) const {
        return std::format("(hslider(\"{} {}\",{:.4f},{:.4f},{:.4f},0.001):si.smoo)", Name, label, init, lo, hi);
    }

    std::string Instrument() const {
        switch (Index % 6) {
            case 0: // subtractive polysynth
                return std::format(
                    "{0}voice(i) = os.sawtooth(({1:.4f}+{2})*(i+1)*0.5)*en.adsr(0.01,0.1,0.7,0.3,{0}gate) : fi.resonlp({3},{4},1);\n"
                    "{0}inst = par(i,8,{0}voice(i)) :> *(0.1);\n",
                    Name, 110 * Scale, Offset, Slider("cutoff", 900 * Scale, 50, 8000), Slider("q", 2, 0.5, 10)
                );
            case 1: // drum kit
                return std::format(
                    "{0}inst = sy.kick({1:.4f}+{2},0.01,0.001,0.3,2,{0}gate) + sy.hat({3:.4f},8000,0.001,0.05,{0}gate)*{4}"
                    " + sy.clap({5:.4f},0.001,0.1,{0}gate);\n",
                    Name, 45 * Scale, Offset, 317 * Scale, Slider("hat", 0.4, 0, 1), 1500 * Scale
                );
            case 2: // FM
                return std::format(
                    "{0}fmv(i) = os.osc({1:.4f}*(i+1)+{2} + {3}*os.osc({4:.4f}*(i+1)))*en.ar(0.01,0.5,{0}gate);\n"
                    "{0}inst = par(i,6,{0}fmv(i)) :> *(0.15);\n",
                    Name, 220 * Scale, Offset, Slider("index", 120, 0, 900), 331 * Scale
                );
            case 3: // plucked strings
                return std::format(
                    "{0}inst = par(i,6,pm.ks(pm.f2l({1:.4f}*(1+i*0.25)+{2}),{3},{0}gate*no.noise)) :> *(0.2);\n", Name, 130 * Scale, Offset,
                    Slider("damp", 0.2, 0, 1)
                );
            case 4: // modal drum and bass
                return std::format(
                    "{0}inst = sy.additiveDrum({1:.4f}+{2},(1,1.3,2.4,3.2,4.1,5.7),(1,0.6,0.4,0.3,0.2,0.1),0.4,0.01,0.6,{0}gate)"
                    " + sy.dubDub({3:.4f},{4},4,{0}gate);\n",
                    Name, 160 * Scale, Offset, 82 * Scale, Slider("dub", 1200, 50, 6000)
                );
            default: // detuned triangles through a Moog filter
                return std::format(
                    "{0}inst = par(i,4,os.triangle({1:.4f}*(1+i*0.007)+{2})) :> ve.moog_vcf({3},{4}) : *(0.3);\n", Name, 98 * Scale, Offset,
                    Slider("res", 0.6, 0, 0.95), Slider("moog", 1400, 50, 6000)
                );
        }
    }

    std::string Effect() const {
        switch ((Index / 6 + Index) % 3) {
            case 0: return std::format("ef.cubicnl({},0)", Slider("drive", 0.3, 0, 1));
            case 1: return std::format("ef.echo(1,{:.4f},{})", 0.11 * Scale, Slider("fb", 0.3, 0, 0.9));
            default: return std::format("pf.phaser2_mono(4,0,1000,300,1.5,8000,{},1,0.3,0)", Slider("speed", 0.5, 0, 10));
        }
    }

    // A gated instrument through a channel strip to stereo and two sends.
    std::string Source() const {
        return std::format("{0}gate = os.lf_squarewave({1:.4f}) > 0;\n", Name, 1.0 + 0.11 * Index) + Instrument() +
            std::format(
                   "{0}strip = fi.highpass(2,{1}) : fi.low_shelf({2},{3:.4f}) : fi.peak_eq({4},{5:.4f},{6:.4f})"
                   " : fi.high_shelf({7},{8:.4f}) : co.compressor_mono({9},{10},0.01,0.2) : {11};\n",
                   Name, Slider("hp", 40, 20, 800), Slider("low", 1, -12, 12), 180 * Scale, Slider("mid", -2, -12, 12), 1100 * Scale, 500 * Scale,
                   Slider("high", 2, -12, 12), 6000 * Scale, Slider("ratio", 3, 1, 20), Slider("thresh", -18, -60, 0), Effect()
            ) +
            std::format(
                   "{0} = {0}inst : {0}strip : *({1}) <: *({2}), *(1-{2}), *({3}), *({4});\n", Name, Slider("gain", 0.7, 0, 1), Slider("pan", 0.5, 0, 1),
                   Slider("rev", 0.2, 0, 1), Slider("dly", 0.1, 0, 1)
            );
    }
};

// The middle track's frequency depends on edit, so consecutive edits change one number.
std::string Project(int tracks, int edit) {
    std::string source = "import(\"stdfaust.lib\");\n", names;
    for (int t = 0; t < tracks; ++t) {
        const Track track{std::format("t{}", t), 1.0 + 0.013 * t, t, t == tracks / 2 ? edit : 0};
        source += track.Source();
        names += (t ? "," : "") + track.Name;
    }
    return source +
        "bus(l,r,a,b) = l,r,(a <: re.zita_rev1_stereo(20,200,6000,3,2,48000)),(b : ef.echo(1,0.375,0.4) <: _,_) :> _,_;\n"
        "master = par(c,2,fi.low_shelf(1,120) : fi.high_shelf(1,9000)) : co.compressor_stereo(2,-10,0.01,0.2) : par(c,2,co.limiter_1176_R4_mono);\n"
        "process = " +
        names + " :> bus : master;\n";
}

// Median share of the block period spent computing, in percent of one core.
double AudioLoad(const std::shared_ptr<const NativeCode> &code) {
    constexpr int Rate = 48000, Block = 512, Warmup = 20, Blocks = 120;
    const auto dsp = Native::Create(code);
    dsp->Init(Rate);
    Buffers audio(dsp->Inputs(), dsp->Outputs(), Block);
    std::vector<double> ms;
    double peak = 0;
    for (int k = 0; k < Blocks; ++k) {
        const auto start = Clock::now();
        dsp->Compute(Block, audio.Ip.data(), audio.Op.data());
        if (k >= Warmup) ms.push_back(Ms(start));
        for (const double v : audio.Out[0]) peak = std::max(peak, std::abs(v));
    }
    if (!(peak > 0) || !std::isfinite(peak)) throw std::runtime_error("the project is silent or not finite");
    return 100 * Quantile(ms, 0.5) * Rate / (1000.0 * Block);
}

enum Stage { ParseStage, Evaluate, Propagate, Lower, Emit, Match, Total, StageCount };

struct Compiled {
    faustlens::Graph Graph;
    faustlens::Plan Plan;

    Compiled(Session &session, const std::string &path) : Graph(session, path) {}
    Lowered Signals() const { return {Plan, Graph.Sigs, Graph.Lowered()}; }
};

void Measure(int tracks) {
    const std::string path = "/daw.dsp";
    const int edits = tracks >= 64 ? 5 : 9;
    Session session;
    std::vector<double> ms[StageCount];
    std::shared_ptr<const NativeCode> code;
    std::unique_ptr<Compiled> playing;
    size_t instructions = 0;
    double cold = 0;
    for (int edit = 0; edit <= edits; ++edit) {
        session.SetBuffer(path, Project(tracks, edit));
        double row[StageCount];
        auto start = Clock::now();
        const auto lap = [&](Stage stage) {
            row[stage] = Ms(start);
            start = Clock::now();
        };
        session.TermsOf(path);
        lap(ParseStage);
        // A graph evaluates as it is constructed, so time that stage on its own first.
        faustlens::Evaluate(session, path);
        lap(Evaluate);
        auto next = std::make_unique<Compiled>(session, path);
        const Graph &graph = next->Graph;
        if (!graph.Ok) throw std::runtime_error("the project does not compile");
        graph.Lowered();
        lap(Propagate);
        row[Total] = row[ParseStage] + row[Propagate];
        row[Propagate] -= row[Evaluate];
        next->Plan = Require(graph.Lower());
        lap(Lower);
        code = Require(NativeCode::Publish(Require(arm64::Program::Compile(next->Plan, graph.Ui()))));
        lap(Emit);
        if (playing && MatchState(playing->Signals(), next->Signals()).Fresh) throw std::runtime_error("an edited number loses state");
        lap(Match);
        row[Total] += row[Lower] + row[Emit] + row[Match];
        instructions = next->Plan.Band(Band::Sample).size();
        playing = std::move(next);
        if (edit == 0) cold = row[Total];
        else
            for (int stage = 0; stage < StageCount; ++stage) ms[stage].push_back(row[stage]);
    }
    std::cout << std::format("{:6}", tracks);
    for (const auto &stage : ms) std::cout << std::format(" {:9.1f}", Quantile(stage, 0.5));
    std::cout << std::format(" {:9.1f} {:12} {:9} {:8.1f}%\n", cold, instructions, code->CodeBytes() / 1024, AudioLoad(code)) << std::flush;
}

} // namespace

int main(int argc, char **argv) {
    std::vector<int> sizes;
    for (int i = 1; i < argc; ++i) sizes.push_back(std::atoi(argv[i]));
    if (sizes.empty()) sizes = {12, 24, 48, 96};
    if (std::ranges::any_of(sizes, [](int n) { return n < 1; })) {
        std::cerr << "usage: faustlens_daw [TRACKS]...\n";
        return 1;
    }
    int status = 0;
    CompileThread([&] {
        try {
            PrepareThread();
            std::cout << "tracks     parse  evaluate propagate     lower      emit     match   rebuild      cold instructions   code KB    audio\n";
            for (const int tracks : sizes) Measure(tracks);
        } catch (const std::exception &e) {
            std::cerr << e.what() << '\n';
            status = 1;
        }
    }).Join();
    return status;
}
