// The result of evaluating a program: every circuit made, and which expression and scope each came from.
#pragma once

#include "circuit/Circuit.h"
#include "eval/Scope.h"
#include "files/Session.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace faustlens {

struct MetaSet {
    std::vector<std::pair<std::string, std::string>> Entries;

    void Add(std::string key, std::string value);
};

struct Evaluation {
    Circuits Circuits;
    CircuitId Process = NoCircuit; // of the root definition, which is the root file's process unless Evaluate was given another name
    ScopeId Root = NoScope; // the scope of the body of the root definition

    // What each expression evaluated to in each scope that reached it.
    // NoCircuit for an error, or for a function that nothing gave its arguments.
    FlatMap<uint64_t, CircuitId> Results;
    // The scope of what is inside an expression: the definition it names, its body, or its first iteration.
    FlatMap<uint64_t, ScopeId> Inside;
    // The scope of the function body that a call reached through a definition that only names the function.
    // `osc = oscsin` makes `osc(440)` open on `oscsin`, which has no arguments of its own.
    FlatMap<uint64_t, ScopeId> Reached;
    static constexpr uint64_t Key(ValueId expression, ScopeId scope) { return (uint64_t(expression) << 32) | scope; }

    Inputs Inputs;
    // Excludes syntax errors, which belong to the parses.
    std::vector<Diagnostic> Diags;
    // Declarations of the files and definitions reached.
    MetaSet Metadata;

    // Return syntax errors at their current positions, then evaluation errors.
    std::vector<Diagnostic> Diagnostics(Session &) const;
};

// Evaluate the root file's process, or the definition that `root` names, as the reference's -pn option does.
// AddNormalForm enables sum normalization in constant simplification, which the reference's FAUST_SIG_NO_NORM turns off.
Evaluation Evaluate(Session &, const std::string &path, bool add_normal_form = true, std::string_view root = "process");

} // namespace faustlens
