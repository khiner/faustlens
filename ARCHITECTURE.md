# Architecture

FaustLens provides Faust compilation, DSP execution, and source-preserving transformations.
Source bytes are authoritative; consumers own documents, editing history, and device orchestration.
Pinned `lib/faust` supplies standard-library data and the test oracle's reference compiler.

## Representations

| Representation | Contents | Ownership |
|---|---|---|
| Text | Source bytes, including comments, formatting, and incomplete input | Consumer buffers |
| Term | Interned surface-syntax values and per-file occurrence refs | Session or consumer-owned syntax pools |
| Circuit | What a program evaluates to: a graph of stages with known channel counts | Evaluation |
| Evaluation | Every circuit made, and the expression and scope that each came from | Graph, or a consumer that keeps it |
| Signal | Hash-consed signal nodes and analysis data | Graph |
| Plan | Instructions, state layout, UI, soundfiles, and foreign-symbol descriptors | Compiled artifact |
| Instance | Registers, state fields, controls, and execution lifecycle | Caller-owned instance |

Term preserves source forms such as `a+b`, `(a,b) : +`, numeric lexemes, and operator spellings.
Evaluation turns Term into Circuit, then propagation constructs Signal.
Each is an immutable value in an arena that gives equal nodes one id, and all four kinds of node have one layout (`Node` in `Arena.h`).
A stage reads only the one before it, so a circuit owns its labels and a signal owns its foreign argument types.
Analysis and lowering produce a Plan shared by both execution paths.
The native backend compiles Plan instructions to an immutable ARM64 artifact, and the interpreter executes Plan instructions directly.
Both use the same instance state, lifecycle, controls, and DSP state transfer.
[README.md](README.md#execution-and-ownership) defines native execution and acceptance budgets.

Equivalent terms share an interned id across files, while each source occurrence has its own ref and byte spans.
Reparsing rebuilds per-file refs and tokens covering every source byte, including whitespace and comments.
Refs and tokens preserve concrete syntax.
Diagnostics recover source ranges through ref traversal.

## Editing

### Structural and evaluated views

A diagram has the stages of Term and the channels of Evaluation.
For example, `par(i, 10, osc(i))` remains one structural stage while its circuit contains the unrolled copies and gives it ten outputs.

`Evaluation` is one immutable value per compile, and says what the program made of each expression in each scope that reached it.
A consumer walks down from the body of `process` in the scope `Root`, looking up `Results` for an expression's circuit and `Inside` for the scope of what it stands for.
A definition can only name a function, as `osc = oscsin` does; `Reached` has the scope in which a call through it evaluated that function's body.
So a stage opened inside a call shows that call's own values, and nothing is evaluated to draw it.

Materialization evaluates the selected source occurrence in its lexical scope, lifts the circuit into Term and splices it into source.
Enclosing function parameters become symbolic bindings, because the source serves every call.
It preserves circuit behavior, including enclosing bindings, and can change surface spelling.
Ambient slots require visible source binder names, and symbolic abstractions receive fresh binders.
Errors and free slots without visible binders are declined.

### Retentive lens contracts

`get` parses text into Term and an occurrence-specific ref tree.
Structural edits attach links from replacement-term paths to the old source refs whose bytes they retain.
`put` applies the resulting splice to the original source.
These links distinguish retained, relocated, and copied occurrences even when their values are equal.

- **Token coverage:** every source byte belongs to one token.
- **Printer round trip:** parsing a printed surface term preserves its value and spelling within the parser's image.
- **PutGet:** parsing an accepted splice produces the intended rewritten program, including surrounding syntax.
- **Hippocraticness:** writing an unchanged view with unchanged correspondence preserves the source byte-for-byte.
- **Retentiveness:** each explicit link preserves its source occurrence's outer-span bytes at the destination, with grammar-required grouping.
- **Edit boundary:** bytes outside the target span remain unchanged.

Swapping equal-valued occurrences can change correspondence and source bytes.
Materialization has an additional semantic contract: lift, splice, parse, and evaluation preserve the circuit.
These contracts are checked by properties and regressions within the tested domains.

### Splicing

An edit contains a target ref, replacement term, and source links.
Composition, deletion, retext, and rewiring preserve links while constructing replacements.
New stages have no source link even when their values equal existing stages.
The lower-level value-rewrite API supports heuristic alignment for callers without explicit correspondence.

Rendering emits retained source fragments and newly printed text.
A monotonic source cursor produces disjoint replacements in source order.
A fragment preceding the cursor is copied into its destination.
All retained regions are collected before comment processing so relocated and copied comments remain associated with their fragments.

- Links remain within the target's outer span.
- Retained fragments receive grouping required by precedence and argument grammar, including commas below the fragment root.
- Comments in replaced gaps are re-emitted once, except where explicit copying duplicates their containing fragment.
- Adjacent fragments receive spacing when concatenation would change token boundaries, such as `3` followed by `.name`.

An operator that already follows an operand keeps its source text, including its line breaks and comments.
A new operator copies the spacing of the nearest one like it, so an inserted stage is laid out like its neighbours.
For `a : b` to `a : x : b`, links retain `a`, `:` and `b`, and the splice only inserts `x :`.

### Parsing and printing

A mode-stacked lexer and recursive-descent parser construct values and refs in one pass.
Expression parsing uses shared operator binding powers also used by the printer.
As in the reference lexer, an unterminated block comment extends to the end of the file, and characters between the attributes of a `<listing>` tag are skipped.
The unterminated comment produces a warning.
Grouping parentheses remain in ref spans, and the printer derives required grouping from precedence, associativity, and grammar position.

Recovery frames preserve enclosing synchronization tokens and match stop tokens at their entry bracket depth.
A failed frame emits a diagnostic and a Hole containing its source bytes and completed children.
Holes print verbatim and evaluate to nothing.
This recovery policy keeps incomplete source editable.

Tree-sitter provides an independent acceptance and token-boundary oracle.

Each edited file is reparsed in full.
The printer emits single-line expressions and line-separated statements, preserving existing formatting through retained spans.

## Compiling after an edit

A compile is a function of parsed files.
`Session` keeps each file's text and parse, and parses a file again only when its text changes.
Everything after parsing belongs to one `Graph`: its evaluator, circuits, scopes, and signals all start empty and are discarded together.
No result can therefore depend on earlier edits, and there are no dependencies to track.

While it evaluates, a compile records its `Inputs`: the interned root of every file it read, and the path that every import, `library`, and `component` resolved to.
When `Session::Unchanged(inputs)` holds, compiling again would give the same program, so a consumer keeps the one it has.
Terms exclude layout and comments, so editing those never compiles.
Syntax errors are read from the current parses, and other diagnostics name a term, so both stay in place when text moves.

Within one compile, evaluation memoizes by `(value id, scope id)`.
Interned scopes preserve binding order and lexical scope.
Signal construction shares equal nodes, and passes index results by node id.
Output-sensitive iteration uses sorted or insertion order, including in the hash tables of `Flat.h`, so equal inputs give an identical Plan.

A whole compile has to be fast enough to follow each edit, so passes visit only live nodes and avoid searches that grow with the program.
`benchmark/Daw.cpp` measures this on generated multitrack projects.

File resolution uses these layers in order:

1. Open editor buffers.
2. The importing file's directory.
3. Disk search paths.
4. Embedded standard-library sources.

The embedded `old/` and `dx7/` libraries also resolve by bare name, as in an installed Faust.

Each compile resolves every path again, so a file that appears later is found.
Disk text is cached until the consumer reports a change with `Touch`.
Imported definitions merge into file scopes; component and library targets are read when evaluation reaches them.
An import cycle is an error.
Evaluation cycles are detected independently by in-flight memo keys and a depth bound.

### Sessions, threads and lifetimes

A Session requires external synchronization.
Its term pool is append-only for its lifetime, and every graph made from it refers to those terms.
A Graph must not outlive its Session.
Parsing is deterministic, so two sessions that hold the same text number its refs identically.
A consumer can parse the text it edits in one session, compile it in another on a different thread, and find the evaluation of a ref by listing the compiler's term for each.

Parsing and evaluation recurse to fixed depth limits.
`CompileThread` provides the 64 MB stack that they need; a secondary thread's default of 512 KB overflows on some of the physical-modeling examples.

## Compilation

Evaluation performs desugaring, application, pattern matching, lexical scoping, iteration, label substitution, and metadata collection.

An expression evaluates to a circuit, to a function, or to nothing after an error, which is reported once.
A circuit is finished: it holds the kinds of `faust::Box` that can remain after evaluation, and its channel counts are known because its parts were checked when it was made.
A function still waits for something: a lambda or `case` for arguments, a component or environment for use, a pattern for a match.
An operator with a function among its operands is a function too, so `take(2, (f, g))` can select one.
Functions stay inside the evaluator.
The program's result, an operand of a primitive, and a counted or modulated expression are finished by applying each remaining function to a slot, its unknown argument.
A constant (an iteration count, a widget bound, a numeric pattern argument, a function argument) is the number that a circuit's signal simplifies to.
The evaluator propagates the circuit in its own signal arena and simplifies it without promotion, so `0 * x + 2` and a waveform's size are constants.
A constant zero divisor found there is an error even when the value is unused.
A route's sizes and entries are read after propagation alone.

Propagation gives a circuit its input signals and returns its output signals.
`:`, `<:` and `:>` connect channels by one rule, `ForEachWire`: the shorter side repeats, and wires that meet at an input add.
A diagram draws its wires by the same rule.
Recursive groups reserve an id before constructing branches and intern the completed group afterward.
Group hashing represents self-references with canonical binding positions.
Projections expose current-sample outputs, and feedback reads pass through explicit delays.

Normalization first rebuilds recursive groups.
A member that only delays or copies another signal is replaced by delayed reads of that signal.
The remaining definitions form one minimal group per strongly connected component of the projection graph.
A definition outside any cycle becomes a plain expression, unread definitions are removed, and structurally equal groups are one node.
Members that read each other at the current sample are ordered so each comes after the members it reads.

Type analysis computes integer/real nature, constant, block, or sample variability, and an interval for each signal.
A node never changes and its types depend only on the nodes it reaches, so each graph has one `Types` table that infers a node once.
A pass asks for the types reachable from its roots, which costs only the nodes added since the last pass.
Interval analysis bounds delays and indices, controls buffer sizing and clamping, and reports unbounded delay requirements.
Recursive bounds are affine functions of time over a 2^31-sample horizon, solved per strongly connected component by Kleene iteration with widening and narrowing.
A descending probe bounds contracting loops, a growing bound has a rate, and an integer bound past int32 becomes the whole int32 range.
Audio inputs are unbounded, and integer arithmetic wraps in its bounds.
Promotion inserts casts around simplification to preserve Faust conversion behavior.
Ordered arithmetic normalization preserves reproducible association, which affects numerical results in feedback networks.
In a sum, terms reading recursive state come last.
A table index is clamped unless its interval is in range and no float conversion contributes to it.

Constant propagation runs on the normalized graph before lowering.
A value whose interval is a single point becomes that constant unless its subtree contains an attach or a bargraph.
A control with one possible value is therefore absent from both the Plan and the UI.
`Graph::Outs` is the normalized graph, and `Graph::Lowered` is the propagated graph that `Lower` and `Ui` read.
The simplifier appends each division, remainder, `fmod` and `remainder` built with a constant zero divisor to `Signals::DivisionsByZero`.
`Graph` rejects a program that adds one during normalization, `Lower` rejects one that adds one during constant propagation, and `Graph` rejects a program without outputs.

Plan lowering schedules init, control, and sample instructions with numbered values.
Instance storage retains values read across bands or defined under guards.
Each executor owns its temporary storage.
Each delayed signal uses one history buffer sized for its maximum delay.
A delayed signal that reads a group still being emitted is read from its history first and computed after that group.
Bounded init loops fill tables and waveforms.
Guards preserve inactive outputs in state fields across frames.
Select instructions evaluate all branches before selecting a result.
Table dependencies order reads after writes, and attach retains the attached operand's effects.
A delayed attach has its own history buffer.

The instance resolves scalar foreign symbols through a host registry.
Unresolved symbols produce diagnostics and zero-valued reads.

## Runtime and reload

### Instance lifecycle

| Operation | Effect |
|---|---|
| Constants(sampleRate) | Run rate-dependent initialization and table fills |
| ResetControls() | Restore declared UI initial values |
| Clear() | Reset runtime history while preserving init-band writes |
| Init(sampleRate) | Run Constants, ResetControls, and Clear in order |
| Compute(frames, in, out) | Run the control band once and the sample band per frame |

Compilation, allocation, and destruction occur outside the audio callback.
Execution preserves the calling thread's rounding and denormal settings.
UI controls and bargraphs use aligned, relaxed atomic 64-bit accesses between threads.

The UI descriptor preserves group paths, widget bounds, and metadata.
Labels support group prefixes, parent paths, and evaluated iteration substitutions.

The host supplies a decoding callback for soundfile URLs.
Missing audio uses the reference silent defaults and reports diagnostics.

### DSP state transfer

An edited program continues the sound of the one it replaces by copying its delay lines and scalar state.
`MatchState` finds the old field for each new one by comparing the two signal graphs, using no source positions.

- A signal that both programs compute identically keeps its state exactly.
- The rest are paired by walking both graphs from the outputs, so a filter keeps its state when its cutoff or its input changes.
  Sum and product operands pair by content, then by coefficients or delay lengths, and then in order.
- A recursive signal that does not resemble its partner is looked up by its feedback: how its definition reads its own past, apart from its input.
  This finds stages that moved and the contents of a feedback loop that changed.
- A signal without a counterpart starts from its initial state.

Matched delay buffers copy their common history relative to the write head and zero additional slots.
Lowering omits table index clamps when a signal's bounds make them unnecessary, so each Plan field records the bounds it relies on.
A value from a signal that changed is limited to those bounds, and a value that is not finite becomes zero.

Tables, soundfiles, and controls are not transferred.
A waveform keeps its read position but not its samples.

Match fields from immutable Plans and signals before publication.
Apply the transfer while both instances are idle, or at a callback boundary before executing the replacement.
Copying allocates nothing and scales with the transferred history size.
The consumer owns publication, crossfading, and instance retirement.

## Library boundaries

`faustlens_compiler` provides parsing, file resolution, evaluation, signal analysis, Plan lowering, and ARM64 compilation.
`faustlens_arm64` generates code and serializes artifacts using the shared layout in `faustlens_layout`.
`faustlens_runtime` provides shared instance state, controls, foreign bindings, and soundfile storage.
`faustlens_native` binds and publishes ARM64 artifacts and creates instances sharing executable code.
`faustlens_interp` executes Plan instructions directly.
`faustlens_migrate` provides optional DSP state transfer.
`faustlens_lens` provides source and definition queries, printing, splicing, structural edits, and scope-aware materialization.
Standalone native builds include the compiler and shared runtime and require only the embedded Faust libraries as third-party source data.

## Consumers

[FaustEditor](../FaustEditor/README.md) owns documents, history, diagrams, selection, widgets, compilation scheduling, and audio-device lifecycle.
It translates user commands into FaustLens edits and applies their source replacements through its history.
[AudioGraphEstimation](../AudioGraphEstimation/README.md) owns objectives, fitting, prediction assessment, and topology search policy.
Both consumers use the same pinned compiler and runtime.

`DefinitionOf` and `Inside` find where the source writes what an expression stands for, through scopes, imports, libraries and components.
They resolve names by position and never evaluate, so a consumer can show and edit a definition while the program does not compile.
A function stands for its body, however many lambdas write it.
`ControlOrigins` returns the expressions that evaluated to each control.
The consumer chooses which matching file to display.

## Scope and validation

The compiler covers Faust's definition language, block-diagram algebra, signal processing, and native and interpreted execution.
Scope includes lexical scoping, pattern matching, imports, iterations, metadata, route, local-definition modification, and modulation.
Fixed-point code generation, additional text backends, reference API compatibility, MIDI/OSC, polyphony, and compiling foreign C are outside the current scope.

The oracle covers 101 programs at five levels:

| Output | Comparison |
|---|---|
| .box | Declared metadata, channel counts, and numerical behavior |
| .nonorm.sig | Unnormalized signal graph structure and literals, up to member order within a group |
| .type | Supported nature, variability, and interval projections |
| .fir | UI structure |
| .ir | Reference impulse protocol and numerical tolerance |

The oracle also covers the 272 programs under `lib/faust/examples`.
Each has the reference's verdict (`.accepted` or `.rejected`) and, when its generated C++ builds with the Faust architecture headers alone, an `.ir`.
Their harness, `test/conformance/examples_arch.cpp`, is the impulse protocol without the MIDI messages that the reference harness sends to every MIDI-mapped control.
Tests require the same verdict from FaustLens and the same response within the impulse tolerance.
The remaining accepted examples call foreign C functions, so only their verdict is compared.

Regeneration uses the pinned reference compiler, explicit corpus search paths, and double precision.
The reference C++ is built at `-O3` without multiply-add contraction, which FaustLens does not perform.
Precision bits follow the reference's unchecked float-to-int casts as ARM64 evaluates them.
Tests require every corpus program to compile and compare numerical results independently.
Focused probes cover conversion, remainder, shifts, composition, routing, and index clamping.

Source-editing properties check token coverage, print/parse consistency, identity splices, retained correspondence, and bounded full-program reparsing.
Every name in the corpus and the libraries must lead to the definition that evaluation uses, and every stage that opens must have a scope and a result.
Additional tests compare compiles in an edited session with fresh ones, types inferred across passes with types inferred at once, DSP state transfer, and native publication lifetimes.
The session comparison edits the program, an imported file, a library, and a component, and covers errors, their positions, and metadata.
FaustEditor tests audio continuity, widget history, and application publication.
ASan and UBSan builds exercise the same suites with memory and undefined-behavior checks.
Build and oracle commands are in [README.md](README.md).

## Repository layout

| Directory | Responsibility |
|---|---|
| src/syntax | Lexer, parser, terms, refs, diagnostics, printer, and splices |
| src/files | Overlay VFS, embedded libraries, and the parsed-file session |
| src/eval | Evaluation, scopes, and lifting a circuit back to a term |
| src/circuit | Circuits and labels |
| src/signal | Signal graphs, analysis, normalization, Plan, and UI descriptors |
| src/arm64 | Native code generation and artifact serialization |
| src/runtime | Native publication, interpreter, shared state, DSP state transfer, foreign symbols, and soundfiles |
| src/query | Source positions of terms, definitions of names, and the expressions that declare controls |
| test | Unit, property, and reference-conformance checks |
| lib | Pinned dependency submodules |

Embedded standard-library data preserves upstream bytes and records its revision with third-party notices.
