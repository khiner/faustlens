// Evaluate Term to Box with memo keys (value id, environment id).
// Pools and memos start empty for every compile, so a result depends only on the files it reads.
#pragma once

#include "box/Box.h"
#include "eval/Env.h"
#include "eval/Fold.h"
#include "files/Session.h"
#include "signal/Propagate.h"

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace faustlens {

// Environment closures cannot be applied.
inline constexpr uint8_t TermClosure = 0, EnvClosure = 1;

struct MetaSet {
    std::vector<std::pair<std::string, std::string>> Entries;

    void Add(std::string key, std::string value);
};

struct Evaluator {
    Session &Session;
    Terms &Terms;
    std::string Root;
    Boxes Boxes;
    Envs Envs;
    Inputs Inputs;
    // Excludes syntax errors, which belong to the parses.
    std::vector<Diagnostic> Diags;
    // Declarations of the files and definitions reached so far.
    MetaSet Metadata;

    // AddNormalForm enables sum normalization in constant simplification, which the reference's FAUST_SIG_NO_NORM turns off.
    Evaluator(faustlens::Session &, std::string root, bool add_normal_form = true);
    Evaluator(const Evaluator &) = delete;
    Evaluator &operator=(const Evaluator &) = delete;

    // Return the root file's normalized process or an Error box.
    BoxId Process();
    // Return syntax errors at their current positions, then evaluation errors.
    std::vector<Diagnostic> Diagnostics() const;

    BoxId Eval(ValueId, EnvId);
    // Normalize closures and pattern matchers to symbolic circuits.
    BoxId ToSymbolic(BoxId);
    // Lexical body context for symbolic lambda normalization.
    EnvId SymbolicEnvironment(ValueId lambda, EnvId);

    // Merge a file's definitions with those it imports, or return nullopt while its own imports are being read.
    std::optional<EnvId> Layer(const std::string &path);
    EnvId BuildLayer(std::span<const ValueId> stmts, EnvId parent, StrId file, std::string_view file_key, std::span<const Binding> imported);
    // Return the layer inside an `environment` expression.
    EnvId EnvironmentLayer(ValueId environment, EnvId);
    // Report definitions excluded from double precision.
    bool Admitted(ValueId stmt);
    std::optional<std::string> Resolve(const std::string &importer, const std::string &spec);

    std::map<std::string, std::optional<EnvId>> Layers;
    FlatMap<uint64_t, BoxId> Memo;
    FlatMap<uint64_t, EnvId> SymbolicEnvs;
    FlatMap<uint64_t, BoxId> PmMemo; // on (rules, env)
    FlatMap<BoxId, BoxId> Symbolic;
    std::vector<std::vector<std::pair<std::string, std::string>>> MetaGroups;
    uint32_t Depth = 0;
    ValueId SubjectNow = NoTerm; // source term for nested diagnostics

    StrId ProcessName = 0, LetrecBody = 0;

    // Copy children before Make or Push can reallocate their pools.
    std::vector<ValueId> TermKids(ValueId t) const {
        const auto k = Terms.Children(t);
        return {k.begin(), k.end()};
    }
    std::vector<BoxId> BoxKids(BoxId b) const {
        const auto k = Boxes.Children(b);
        return {k.begin(), k.end()};
    }

    BoxId RealEval(ValueId, EnvId, bool pattern);
    // Bind identifiers in pattern arguments and resolve application callees.
    BoxId EvalInPattern(ValueId, EnvId);
    BoxId EvalIdent(StrId, EnvId, ValueId subject);
    BoxId EvalBinding(const Binding &, EnvId layer);

    // Enable numeric-tuple folding only for source or desugared sequential composition.
    BoxId Compose(BoxKind, BoxId a, BoxId b, ValueId subject, bool fold = true);
    BoxId Apply(BoxId fun, std::span<const BoxId> args, ValueId subject);

    BoxId EvalCase(ValueId rules, EnvId);
    // Match one argument against all remaining rules.
    BoxId MatchArgument(BoxId pm, BoxId arg, ValueId subject);
    bool MatchPattern(BoxId pattern, BoxId arg, EnvId &rule_env);

    BoxId SimplifyPattern(BoxId);
    BoxId Iterate(IterKind, StrId var, int32_t n, ValueId body, EnvId, ValueId subject, bool pattern);
    // Return the environment of the file that spec names from env, or NilEnv.
    EnvId Target(EnvId env, const std::string &spec);
    BoxId Modulate(ValueId modulator, ValueId body, EnvId, ValueId subject);
    BoxId Implant(BoxId box, std::span<const std::string> path, BoxId slot, int32_t ins, BoxId circuit, bool &matched);

    // Constants are read from signals, as in the reference: a box with no inputs is propagated in ConstSigs.
    // Numeric returns the Int or Real box that a box's single output simplifies to,
    // Error when the signal divides by a constant zero, and NoBox otherwise.
    BoxId Numeric(BoxId, ValueId subject);
    // Return the outputs of a box when propagation alone makes every one a number.
    std::optional<std::vector<Num>> Literals(BoxId);
    std::vector<SigId> ConstantSignals(BoxId, ValueId subject, bool &divides_by_zero);
    bool AddNormalForm;
    Signals ConstSigs;
    Propagator ConstProp{Boxes, Terms, ConstSigs};
    FlatMap<BoxId, BoxId> NumericMemo;

    std::optional<Num> EvalNumber(ValueId, EnvId, ValueId subject);
    int32_t Eval2Int(ValueId, EnvId, ValueId subject, bool &ok);
    double Eval2Double(ValueId, EnvId, ValueId subject, bool &ok);
    StrId EvalLabel(StrId raw, EnvId, ValueId subject);

    std::vector<Binding> BindingsFromDefs(std::span<const ValueId> defs, ValueId subject, BindKind, EnvId closure_env);
    ValueId DefinitionTerm(std::span<const ValueId> clauses, ValueId subject);
    ValueId LetRecToWith(ValueId);
    ValueId NestLambda(std::span<const ValueId> params, ValueId body);

    void Raise(Code, ValueId subject, std::string payload = {}, Severity = Severity::Error);
    BoxId Fail(Code, ValueId subject, std::string payload = {});
};

} // namespace faustlens
