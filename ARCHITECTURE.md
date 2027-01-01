# Architecture

FaustLens compiles Faust source and edits it in place.
The source text is the only document. Every edit is a text change, including an edit made in a diagram.

## Pipeline

```
Text -> Term -> Circuit -> Signal -> Plan -> ARM64 code or interpreter
```

| Representation | Contents | Directory |
|---|---|---|
| Term | Syntax tree, with a source position for each node | `src/syntax` |
| Circuit | Evaluated block diagram, with a known channel count for each part | `src/circuit`, `src/eval` |
| Signal | Graph of the operations that compute each output | `src/signal` |
| Plan | Instructions, state layout, and controls | `src/signal` |
| Program | ARM64 code for a Plan | `src/arm64` |
| Instance | State and control values of a running program | `src/runtime` |

Each step only uses the result of the previous step.
Terms, circuits, and signals are immutable, and equal nodes share one id (`src/Arena.h`).

## Compiling

A `Session` holds file text and parses. A `Graph` is one compile.

Every compile starts over from the parsed files, so the result does not depend on earlier edits.
This has to be fast enough to run after every edit.
Compiler passes only visit live nodes and avoid searches that grow with the program.
`benchmark/Daw.cpp` measures rebuilds of large projects.

- The session only parses a file again when its text changes.
- `Evaluation::Inputs` lists the parsed files and resolved imports. If they are unchanged, so is the program.
  Comments and layout are not part of a term, so changing them does not require a compile.
- Imports resolve to open buffers, then the importing file's directory, then search paths, then the embedded standard libraries.
- Call `Session::Touch` when a file changes on disk.
- A session is not thread-safe, and must outlive its graphs.

### Evaluation

Evaluation turns the terms of a program into one circuit.
It applies functions, matches patterns, expands iterations, and resolves names.

An expression evaluates to a circuit or a function.
A circuit is a finished block diagram with checked connections.
A function is a lambda, a `case`, or an operator with a function among its operands. Functions only exist in the evaluator.
A function that remains in the program is applied to symbolic inputs.

Constants, such as iteration counts and widget bounds, are computed as Faust does: convert the circuit to a signal and simplify it.

`Evaluation` keeps the circuit of each expression in each scope.
An editor can use it to draw channel counts and the values inside a call without evaluating again.

### Signals

1. **Normalize.** Split recursion into minimal groups, merge equal ones, and simplify arithmetic.
   The order of floating-point operations is fixed, because it changes the results of feedback networks.
2. **Infer types.** Find each signal's number type, rate (constant, block, or sample), and range.
   Ranges set delay buffer sizes and remove unnecessary index clamps.
3. **Propagate constants.** Replace each signal that can only have one value.
   A control with one possible value is removed from the program and its UI.
4. **Lower.** Schedule instructions to run at initialization, once per block, or once per sample.
   Each delayed signal gets one buffer, sized for its longest delay.

### Numbers

- Reals are 64-bit. Generated code does not reorder or fuse operations.
- Integers are 32-bit and wrap on overflow.
- Real-to-integer conversion truncates and saturates. NaN becomes zero.
- Integer division by zero gives zero, and the remainder is the dividend. A constant zero divisor is a compile error.

## Editing

An edit replaces one expression.
It contains the new term, and links from parts of that term to the source text they came from.
`SpliceContext` copies the linked text and prints the rest.
An edit that a person typed contains their text as well, which is written as they typed it.
An extraction also moves the text of its expression into a new definition, in a `with` of the definition or `case` rule that holds the expression.

Links are necessary because equal expressions share one term.
They record which occurrence was kept, moved, or copied.

Edits have these guarantees:

- Text outside the edited expression does not change, apart from the definition that an extraction adds.
- Writing back an unchanged expression does not change the text.
- Kept expressions keep their comments and layout. New operators copy the spacing of nearby ones.
- Parsing the new text gives the intended program. Parentheses are only added where needed.

This makes parsing and splicing a *lens*: a pair of functions that keep the source and the edited view consistent.

The parser accepts incomplete source. It turns an unreadable item into a hole, which prints back unchanged.
An incomplete item, which is only missing a `;`, a closing bracket or an operand, keeps its syntax tree: the parser reports what is missing and continues, and puts an empty hole in place of a missing operand.
Both kinds of item end before the next definition, import or declaration. An unclosed list of definitions holds the definitions after it.
The queries below read the definitions and imports of an incomplete item. `import` puts the definitions of a file into the scope of the import statement, so an imported file can use what the importing file defines. A query that is given the main file of the program looks up an identifier of an imported file in that file first, and then around each statement that imports it.

| Function | Use |
|---|---|
| `EditContext` | Add, remove, retype, extract, and rewire stages |
| `Expand` | Replace an expression with source for the circuit it evaluates to |
| `DefinitionOf`, `Inside` | Find the source of a definition, without evaluating |
| `NamesAt`, `MembersAt` | List the names that an expression at some place can use, and what the libraries in scope define |
| `UndefinedIn` | Find undefined identifiers in a file, or in text typed in place of an expression |
| `AtCursor` | Find the expression that a cursor is in |
| `ControlOrigins` | Find the expressions that declare each control |

## Running

Native code and the interpreter share one `Instance` interface, state layout, and set of controls.

- `Init` fills tables, resets controls, and clears state. Call it before `Compute`.
- `Compute` runs the block instructions once, then the sample instructions for each frame.
- Create and destroy instances off the audio thread.
- `Clone` returns another instance that shares the compiled program and starts from a copy of the state.
- Controls and meters can be read and written from another thread.
- FaustLens does not read audio files. The application provides a `SoundfileReader` that decodes them.
- MIDI, OSC, and polyphony are handled by the application, as with the Faust compiler.
  `UiNode::Meta` contains the `[midi:…]` and `[osc:…]` settings of each control, and `Evaluation::Metadata` contains `declare options`.
  FaustEditor plays notes and sets controls from MIDI this way.
- The `Registry` binds foreign functions and variables. It must outlive the code that uses it.

### Keeping state

`MatchState` pairs the state of an old and a new program by comparing their signal graphs:

1. Identical signals keep their exact state.
2. Other signals are paired by position, starting from the outputs.
   A filter keeps its state when its input or cutoff changes.
3. Unpaired recursive signals are paired by the structure of their feedback.
   This finds stages that moved.
4. The rest start from their initial state.

Tables, soundfiles, and controls are not copied.
Values from changed signals are limited to the inferred range of the new signal.

Call `MatchState` off the audio thread, and `TransferState` between blocks. `TransferState` does not allocate.
FaustLens does not switch the audio to the new program. The application does that, with a crossfade if needed.

## Libraries

| Target | Contents |
|---|---|
| `faustlens` | Everything below |
| `faustlens_compiler` | Source to ARM64 code, without a runtime |
| `faustlens_native` | Compiler and native runtime |
| `faustlens_interp` | Interpreter |
| `faustlens_backends` | Choice of native code or interpreter |
| `faustlens_migrate` | State transfer |
| `faustlens_lens` | Editing and source queries |

## Tests

- `test/conformance` compares each compiler stage and the audio output with the reference Faust compiler.
  It covers 101 test programs and 272 examples.
- `test/property` checks parsing, editing, definitions, sessions, and state transfer on the same programs and the standard libraries.
- `test/unit` covers individual features.
- `faustlens_acceptance` compares the parser with tree-sitter-faust.

## Unsupported Faust features

- Fixed-point code
- Output languages other than ARM64
- Compiling foreign C code
