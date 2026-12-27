# FaustLens

FaustLens is a [Faust](https://faust.grame.fr) compiler and source-editing library.

- Compile Faust to native ARM64 code without LLVM
- Edit a program as text or as a diagram. Both change the same source file, and diagram edits keep its comments and formatting
- Replace a running program without resetting its delay lines and filters
- Compute derivatives of the outputs with respect to controls

[FaustEditor](https://github.com/khiner/FaustEditor) uses FaustLens to edit programs as text and diagrams while they play.

## How it works

FaustLens implements the Faust language with its own compiler. Its steps match those of the [Faust compiler](https://github.com/grame-cncm/faust):

![The compile steps of Faust and FaustLens, side by side](docs/pipeline.svg)

| Faust | FaustLens | Difference |
|---|---|---|
| Box, from the parser | Term | Both are syntax trees. FaustLens also records where every node is in the source. Faust only records this for names. |
| Box, evaluated | Circuit | Faust uses one type before and after evaluation. A Circuit is always evaluated, so its channel counts are known. |
| Signal | Signal | Both are graphs of the operations that compute each output. |
| Schema | Diagram, then Layout | A Schema holds both the parts to draw and their positions. A Diagram holds the parts and links them to the source, and a Layout holds the positions. |
| FIR | Plan | FIR is a tree of statements, made to translate into many languages. A Plan is a flat list of instructions, close to machine code. |
| C++, LLVM, WebAssembly, and others | ARM64 or interpreter | FaustLens writes machine code itself, so it does not need another compiler. |

The purple boxes are in FaustEditor.
The purple arrows show an edit to the diagram. It only changes the matching source text, which is then compiled like any other edit.

[ARCHITECTURE.md](ARCHITECTURE.md) describes each step.

## Build

FaustLens requires CMake, Ninja, and Homebrew LLVM.
Native code runs on Apple Silicon. Other platforms use an interpreter.

```sh
export CC=/opt/homebrew/opt/llvm/bin/clang CXX=/opt/homebrew/opt/llvm/bin/clang++
git submodule update --init
git -C lib/faust submodule update --init libraries
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
ninja -C build
```

## Compile from the command line

```sh
build/cli/faustlens-compile program.dsp -o program.f64
```

Add import directories with `-I`. Compile a definition other than `process` with `-pn name`.
The `.f64` file contains the compiled program. Load it with `arm64::Program::Decode`.
It contains machine code, so only load files you trust.

## Use the library

```cmake
add_subdirectory(path/to/faustlens)
target_link_libraries(my_app PRIVATE faustlens_native)
faustlens_sign_jit(my_app)
```

The headers require C++23.

```cpp
#include "runtime/Native.h"
#include "signal/Graph.h"

using namespace faustlens;

Session session;
Graph graph(session, "program.dsp");
for (const auto &d : graph.Diagnostics(session))
    if (d.Severity == Severity::Error) std::cerr << CodeName(d.Code) << ": " << d.Payload << '\n';
if (!graph.Ok) return 1;

auto plan = graph.Lower();
if (!plan) throw std::runtime_error(plan.error());
auto dsp = Native::Compile(*plan, graph.Ui());
if (!dsp) throw std::runtime_error(dsp.error());

(*dsp)->Init(48000);
(*dsp)->Compute(frames, inputs, outputs); // arrays of double channels
```

- After an edit, keep the `Session` and create a new `Graph`.
  If `session.Unchanged(graph.Evaluation.Inputs)` is true, the program is the same.
- Use `CompileThread` to compile off the main thread. The default stack is too small for some programs.
- Use `Instance::Clone` to create several instances of one program, such as the voices of a synthesizer.
- Pass a name as the last argument of `Graph` to compile a definition other than `process`, such as the `effect` of a synthesizer.
- macOS requires the `allow-jit` entitlement to run generated code. `faustlens_sign_jit` adds it.
  Set `FAUSTLENS_SIGN_IDENTITY` to sign a release.

See [Libraries](ARCHITECTURE.md#libraries) for the other targets.

## Compute derivatives

`Differentiate` returns one signal per output and control. Append them to the outputs before lowering:

```cpp
DifferentiateRequest request{.Controls = {"gain"}};
auto derivative = Differentiate(graph.Sigs, graph.Outs, request, graph.Prop.Ui);
if (!derivative.Ok()) throw std::runtime_error(derivative.Error);
graph.Outs.append_range(derivative.Tangents);
```

To differentiate `ma.tanh` and the other hyperbolic functions, create the graph with `MathBindings::Builtin`.
See [Differentiate.h](src/signal/Differentiate.h) for weighted directions and limits.

## Test

The tests compare FaustLens with the reference Faust compiler.
Build it and generate its results once:

```sh
(cd lib/faust/build &&
    cmake -C backends/regular.cmake -DFIR_BACKEND=COMPILER -DINCLUDE_HTTP=OFF -B faustdir -G Ninja . &&
    ninja -C faustdir faust)
test/conformance/regenerate_oracle.sh all
```

Then run the tests:

```sh
ctest --test-dir build --output-on-failure
```

To test with ASan and UBSan, configure another build with `-DFAUSTLENS_SANITIZE=ON` and set `FAUSTLENS_ORACLE_DIR=$PWD/build/oracle`.

## Benchmark

[benchmark/README.md](benchmark/README.md) covers compile time, DSP speed, code size, and memory against Faust C++ and LLVM.
