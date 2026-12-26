#include "Source.h"

using namespace corpus;

namespace {

void Trace(Reference dsp, int block, std::ofstream &file) {
    Buffers data(dsp.Inputs, dsp.Outputs, block, 0.25);
    dsp.Init(dsp.Object, SampleRate);
    dsp.Control(dsp.Object, 1);
    for (int done = 0; done < SampleRate; done += block) {
        const int frames = std::min(block, SampleRate - done);
        dsp.Compute(dsp.Object, frames, data.Ip.data(), data.Op.data());
        for (const auto &channel : data.Out) file.write(reinterpret_cast<const char *>(channel.data()), frames * sizeof(double));
    }
    if (!file) throw std::runtime_error("cannot write output trace");
}

} // namespace

int main(int argc, char **argv) {
    try {
        if (argc != 4) throw std::runtime_error("usage: SOURCE_BENCH source.dsp native|llvm-scalar|llvm-vector TRACE_FILE");
        PrepareThread();
        const auto path = std::filesystem::canonical(argv[1]);
        const std::string backend = argv[2], name = path.stem().string();
        auto compiled = corpus::Compile(path, ReadSource(path), backend);
        auto stage = Clock::now();
        ReferenceOwner dsp(corpus::Create(compiled));
        Reference candidate = dsp.Dsp;
        const double creation = Ms(stage);
        stage = Clock::now();
        candidate.Init(candidate.Object, SampleRate);
        const double initialization = Ms(stage);
        std::ofstream trace(argv[3], std::ios::binary);
        if (!trace) throw std::runtime_error("cannot open output trace");
        for (int block : Blocks) Trace(candidate, block, trace);
        trace.close();
        uint64_t fpcr;
        __asm__ __volatile__("mrs %0, fpcr" : "=r"(fpcr));
        __asm__ __volatile__("msr fpcr, %0" : : "r"(fpcr | (1ull << 24)));
        std::vector<Rendering> rendering;
        for (int block : Blocks) rendering.push_back(Render(candidate, block, 0.25));
        __asm__ __volatile__("msr fpcr, %0" : : "r"(fpcr));
        std::cout << std::setprecision(17) << "{\"case\":" << std::quoted(name) << ",\"backend\":" << std::quoted(backend)
                  << ",\"compile_ms\":" << compiled.Elapsed << ",\"compile_peak_rss_bytes\":" << compiled.PeakRss << ",\"process_peak_rss_bytes\":" << PeakRss()
                  << ",\"create_ms\":" << creation << ",\"init_ms\":" << initialization << ",\"inputs\":" << candidate.Inputs
                  << ",\"outputs\":" << candidate.Outputs;
        std::cout << ",\"render\":";
        size_t b = 0;
        Array(Blocks, [&](int block) {
            const std::vector<double> &ns = rendering[b++].NsPerFrame;
            std::cout << "{\"block\":" << block << ",\"p50_ns_per_frame\":" << Quantile(ns, 0.5) << ",\"p95_ns_per_frame\":" << Quantile(ns, 0.95)
                      << ",\"ns_per_frame\":";
            Array(ns);
            std::cout << '}';
        });
#ifdef BENCH_LLVM
        std::cout << ",\"faust_version\":" << std::quoted(getCLibFaustVersion()) << ",\"target\":" << std::quoted(getDSPMachineTarget())
                  << ",\"options\":" << std::quoted(compiled.Code->getCompileOptions());
#else
        size_t instructions = 0;
        for (const auto &band : compiled.Code->Program().Plan.Bands) instructions += band.size();
        std::cout << ",\"frontend_ms\":" << compiled.Frontend << ",\"emit_ms\":" << compiled.Emission << ",\"publish_ms\":" << compiled.Publication
                  << ",\"instructions\":" << instructions << ",\"code_bytes\":" << compiled.Code->CodeBytes();
#endif
        std::cout << "}\n";
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
