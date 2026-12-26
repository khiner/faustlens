// Compare circuits with a bijection over node and slot ids.
#pragma once

#include "eval/Evaluation.h"

#include <algorithm>
#include <expected>
#include <format>
#include <map>
#include <string>
#include <vector>

namespace faustlens::test {

// Return the first mismatched node pair on failure.
std::expected<void, std::string> Isomorphic(const Circuits &a, CircuitId x, const Circuits &b, CircuitId y);

// Format graph structure for diagnostics.
std::string PrintCircuit(const Circuits &, CircuitId, int max_depth = 6);

// Evaluate a file and format its process.
inline std::string ShapeOf(Session &s, const std::string &path) {
    const Evaluation e = Evaluate(s, path);
    return PrintCircuit(e.Circuits, e.Process);
}

// Normalize metadata keys and duplicate values to reference printing conventions.
std::map<std::string, std::vector<std::string>> DeclareView(const MetaSet &);

// Compare normalized metadata excluding reference-generated keys.
std::expected<void, std::string> SameDeclares(const MetaSet &ours, const MetaSet &theirs);

inline std::string FirstError(const std::vector<Diagnostic> &diags) {
    for (const Diagnostic &d : diags) {
        if (d.Severity != Severity::Error) continue;
        return std::format("{}{}", CodeName(d.Code), d.Payload.empty() ? "" : " " + d.Payload);
    }
    return {};
}

inline bool Raised(const std::vector<Diagnostic> &diags, Code c) { return std::ranges::contains(diags, c, &Diagnostic::Code); }

} // namespace faustlens::test
