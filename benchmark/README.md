# Benchmarks

These benchmarks measure FaustLens on Apple Silicon and compare it with Faust C++ and Faust LLVM.
To measure live reload, see [FaustEditor](https://github.com/khiner/FaustEditor#benchmark).

## Build

[Build FaustLens](../README.md#build) and the [reference compiler](../README.md#test), then:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DFAUSTLENS_BENCHMARKS=ON
cmake --build build
```

Run the benchmarks on an idle machine.

## Rebuild a large project

`faustlens_daw` generates a project with synthesizer, drum, and effect tracks, changes one number, and rebuilds it.

```sh
build/benchmark/faustlens_daw        # 12, 24, 48, and 96 tracks
build/benchmark/faustlens_daw 32 200 # other sizes
```

Results on one core of an Apple M5 Ultra:

| Tracks | Rebuild | Instructions per sample | Audio load |
|---:|---:|---:|---:|
| 12 | 33 ms | 10,144 | 8% |
| 24 | 64 ms | 19,388 | 19% |
| 48 | 129 ms | 37,877 | 43% |
| 96 | 270 ms | 74,853 | 93% |

Rebuild time covers the edit through new code with its state copied. Audio load is the share of one core at 48 kHz.

## Compare with Faust C++

```sh
python3 benchmark/run.py --output build/backend-current.json
python3 benchmark/check.py build/backend-current.json
```

`run.py` measures the programs in `benchmark/dsp`. To add one, put it there and give it a `gain` slider.
`check.py` fails if a result is over budget:

| Measure | Budget |
|---|---|
| Error | `1e-10 * max(1, reference_peak)` |
| Compile time, p95 | 1 ms for 1,000 instructions, 10 ms for 10,000 |
| Executable size | 1 MiB more than the interpreter |
| Peak memory to prepare a program | 32 MiB more than the interpreter |
| Time per block | 1.5 times the faster C++ version, or 0.25 microseconds more, whichever is greater |

## Compare with Faust LLVM

Build the Faust library with LLVM 21, then rebuild the benchmarks with it:

```sh
brew install llvm@21
cmake -S lib/faust/build -B build/faust-llvm -G Ninja \
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DCMAKE_BUILD_TYPE=Release \
    -DLLVM_CONFIG="$(brew --prefix llvm@21)/bin/llvm-config" \
    -DINCLUDE_LLVM=ON -DLLVM_BACKEND=DYNAMIC -DLINK_LLVM_STATIC=OFF \
    -DINCLUDE_DYNAMIC=ON -DINCLUDE_EXECUTABLE=OFF \
    -DINCLUDE_OSC=OFF -DINCLUDE_HTTP=OFF \
    -DINCLUDE_EMCC=OFF -DINCLUDE_WASM_GLUE=OFF
cmake --build build/faust-llvm --target dynamiclib
cmake -S . -B build -DFAUSTLENS_LLVM_LIBRARY="$PWD/lib/faust/build/lib/libfaust.dylib"
cmake --build build
```

Compare compile time, startup, and DSP speed on the programs in `benchmark/dsp`:

```sh
python3 benchmark/run.py --jit --output build/jit-reference.json
python3 benchmark/check.py build/jit-reference.json
```

Compare compile time, DSP speed, code size, and memory on the 101 [Faust impulse test programs](../lib/faust/tests/impulse-tests/dsp):

```sh
python3 benchmark/corpus.py --llvm --output build/impulse-benchmark.json
```

This also writes the results as Markdown tables. Omit `--llvm` to only measure FaustLens.

To measure FaustLens again without repeating the LLVM runs, pass a saved report:

```sh
python3 benchmark/run.py --jit-baseline build/jit-reference.json --output build/jit-current.json
python3 benchmark/corpus.py --llvm-baseline build/impulse-benchmark.json --output build/impulse-current.json
```

Keep the `.traces` directory next to the corpus report. The scripts reject a report from a different machine or different sources.

## Measure derivatives

```sh
python3 benchmark/differentiate.py --output build/differentiation.json
python3 benchmark/differentiate.py --corpus --output build/differentiation-corpus.json
```

The first command compares each program with and without derivatives.
The second also runs the 101 impulse test programs.
The report lists the controls that FaustLens cannot differentiate, and why.

## Method

- All versions use 64-bit floats at 48 kHz, without fast math. Faust C++ uses `-O3`, and Faust LLVM its highest optimization level.
- Faust C++ and LLVM are measured with scalar code and with 32-sample vector code. The corpus uses scalar code unless you pass `--llvm-vector`.
- Each program runs in a new process. DSP speed is measured after a 100 ms warm-up, over nine batches of at least 65,536 frames.
- Compile time runs from source text in memory to executable code.
  FaustLens reads the standard libraries from memory, and Faust reads them from disk.
- The first second of output must match the reference. The tolerance is `1e-10`, scaled up for values above 1.
