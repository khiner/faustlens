// Evaluate terms to circuits, with memo keys (value id, scope id).
// Pools and memos start empty for every compile, so a result depends only on the files it reads.
#pragma once

#include "eval/Evaluation.h"
#include "signal/Propagate.h"

#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace faustlens {

// What evaluation holds while an expression still waits for something: arguments, or the match of a pattern.
enum class FunctionKind : uint8_t {
    Lambda, // payload: the term, aux: its scope
    Component, // payload: the name `process`, aux: its file's scope. Evaluated when it is used.
    Environment, // aux: its scope
    Case, // payload: index of its rules, children: the arguments so far
    Variable, // payload: the name that a pattern binds
    Operator, // form: CircuitKind, payload and aux: a group's label and form, children: operands, at least one a function
};

using FunctionId = uint32_t;

// Children are evaluator results.
struct Functions : Arena<Functions, FunctionKind, FunctionId> {
    std::vector<ValueId> Sources; // by id, the term that first evaluated to each

    ValueId SourceNow = NoTerm;
    void Added(FunctionId) { Sources.push_back(SourceNow); }
};

// An evaluation while it is made.
struct Evaluator : Evaluation {
    // A circuit, or a function, or nothing after an error.
    struct Result {
        static constexpr uint32_t FunctionBit = 0x80000000u;

        uint32_t Id = NoCircuit;

        Result(CircuitId c = NoCircuit) : Id(c) {}
        explicit operator bool() const { return Id != NoCircuit; }
        bool operator==(const Result &) const = default;
        bool IsFunction() const { return Id != NoCircuit && (Id & FunctionBit) != 0; }
        FunctionId Function() const { return Id & ~FunctionBit; }
    };

    Session &Session;
    Terms &Terms;
    std::string Path; // of the root file
    Scopes Scopes;
    Functions Functions;

    Evaluator(faustlens::Session &, std::string path, bool add_normal_form = true, std::string_view root = "process");
    Evaluator(const Evaluator &) = delete;
    Evaluator &operator=(const Evaluator &) = delete;

    // Evaluate the root file's process, then keep of the memo what is meaningful without the functions.
    void Run();

    Result Eval(ValueId, ScopeId);
    // Return the circuit of a result, with a slot for each argument that a function still waits for.
    // Return NoCircuit after an error, or when the result contains a pattern variable.
    CircuitId Finish(Result);
    // Return the scope of a lambda's body when its parameter is a slot.
    ScopeId SymbolicScope(ValueId lambda, ScopeId);
    // Return the scope of the expression that a `with` gives definitions.
    ScopeId WithScope(ValueId with, ScopeId);
    // Return the scope of the recursive bodies of the letrec that defines names in this one.
    ScopeId LetRecScope(ScopeId);

    // Merge a file's definitions with those it imports, or return nullopt while its own imports are being read.
    std::optional<ScopeId> Layer(const std::string &path);
    ScopeId BuildLayer(std::span<const ValueId> stmts, ScopeId parent, StrId file, std::string_view file_key, std::span<const Binding> imported);
    // Return the layer inside an `environment` expression.
    ScopeId EnvironmentLayer(ValueId environment, ScopeId);
    // Report definitions excluded from double precision.
    bool Admitted(ValueId stmt);
    std::optional<std::string> Resolve(const std::string &importer, const std::string &spec);

    // The rules of a `case` with their patterns evaluated.
    struct Rules {
        ValueId Term;
        ScopeId Scope;
        std::vector<std::vector<Result>> Patterns;
    };

    std::map<std::string, std::optional<ScopeId>> Layers;
    FlatMap<uint64_t, uint32_t> Memo; // result ids, by the keys of Results
    FlatMap<uint64_t, ScopeId> SymbolicScopes;
    FlatMap<FunctionId, CircuitId> Finished;
    FlatMap<CircuitId, ScopeId> FedBack; // the scope of the recursive bodies, by the slot that stands for one of them there
    std::deque<Rules> Cases;
    std::vector<std::vector<std::pair<std::string, std::string>>> MetaGroups;
    uint32_t Depth = 0;
    ValueId SubjectNow = NoTerm; // the term being evaluated, which errors are about
    uint64_t KeyNow = 0; // of the evaluation whose scope inside is not known yet, or 0 inside a pattern

    // A component is the process of its file. The root definition is process unless Evaluate was given another name.
    StrId ProcessName = 0, RootName = 0, LetrecBody = 0;
    ValueId LetrecName = NoTerm;

    // Raise errors about a term until the end of a block.
    struct About {
        ValueId &Subject;
        ValueId Outer;
        About(ValueId &subject, ValueId now) : Subject(subject), Outer(std::exchange(subject, now)) {}
        ~About() { Subject = Outer; }
    };

    // Record the scope inside an expression. The first one is where its definition is written.
    void Enter(uint64_t key, ScopeId scope) {
        if (key != 0 && scope != NoScope && !Inside.Insert(key, scope).second) Reached.Insert(key, scope);
    }
    // Return the scope inside what a key evaluated to: of its definition, or else of its function's body once finished.
    ScopeId InsideOf(uint64_t key) const;
    ScopeId BodyScope(Result) const;

    // Copy children before Make or Push can reallocate their pools.
    std::vector<ValueId> TermKids(ValueId t) const {
        const auto k = Terms.Children(t);
        return {k.begin(), k.end()};
    }

    Result RealEval(ValueId, ScopeId, bool pattern);
    // Bind identifiers in pattern arguments and resolve application callees.
    Result EvalInPattern(ValueId, ScopeId);
    Result EvalIdent(StrId, ScopeId);
    Result EvalBinding(const Binding &, ScopeId layer);

    Result MakeFunction(FunctionKind, uint32_t payload, uint32_t aux, std::span<const uint32_t> children = {}, CircuitKind = {});
    // Apply an operator to finished operands, or keep it as a function while any operand is one.
    Result Join(CircuitKind, std::span<const Result> operands, StrId label = 0, uint8_t form = 0);
    // Enable numeric-tuple folding only for source or desugared sequential composition.
    Result Compose(CircuitKind, Result a, Result b, bool fold = true);
    // Return a route between constant channels.
    Result Route(std::span<const CircuitId, 3> parts);
    // Return the operands of a composition or route, finished or not.
    struct Operation {
        CircuitKind Kind = CircuitKind::Count_;
        std::vector<Result> Operands;
    };
    Operation OperationOf(Result) const;

    Result Apply(Result fun, std::span<const Result> args);
    Result ApplyCase(FunctionId, Result arg);
    // Match an argument and bind the pattern's variables in the rule's scope.
    bool Matches(Result pattern, Result arg, ScopeId &);
    // Fold closed scalars inside compositions and routes, so `f(2+3)` matches `f(5)`.
    Result Simplify(Result);

    // Return the circuit with no inputs and no outputs, which an environment or an iteration of nothing is.
    CircuitId NoChannels();
    Result Iterate(IterKind, StrId var, int32_t n, ValueId body, ScopeId, bool pattern);
    // Return the scope of the file that spec names from a scope, or NoScope.
    ScopeId Target(ScopeId, const std::string &spec);
    Result Modulate(ValueId modulator, ValueId body, ScopeId);
    CircuitId Implant(CircuitId, std::span<const std::string> path, CircuitId slot, CircuitId circuit, bool &matched);

    // Constants are read from signals, as in the reference: a circuit with no inputs is propagated in ConstSigs.
    // Return the number that a result simplifies to, the result itself when it is not one number,
    // or nothing when the signal divides by a constant zero.
    Result Reduce(Result);
    bool IsNumber(Result r) const { return r && !r.IsFunction() && Circuits.IsNumber(r.Id); }
    bool AddNormalForm;
    Signals ConstSigs;
    Propagator ConstProp{Circuits, ConstSigs};
    FlatMap<CircuitId, uint32_t> Reduced; // result ids

    // Return the constant that a term evaluates to.
    std::optional<double> EvalNumber(ValueId, ScopeId);
    StrId EvalLabel(StrId raw, ScopeId);

    std::vector<Binding> BindingsFromDefs(std::span<const ValueId> defs, BindKind, ScopeId closure);
    ValueId DefinitionTerm(std::span<const ValueId> clauses);
    ValueId LetRecToWith(ValueId);
    ValueId NestLambda(std::span<const ValueId> params, ValueId body);

    void Raise(Code, std::string payload = {}, Severity = Severity::Error);
    Result Fail(Code, std::string payload = {});
};

} // namespace faustlens
