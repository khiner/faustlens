#pragma once

#include "property/Corpus.h"
#include "syntax/Edit.h"
#include "syntax/Parser.h"
#include "syntax/Splice.h"

#include "doctest.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace faustlens::test {

struct Loaded {
    Terms Terms;
    ParseResult R;
    std::optional<SpliceContext> Ctx;
    std::optional<EditContext> Ed;

    explicit Loaded(const CorpusFile &);

    // Return valid stage insertion positions, excluding waveform numeric lists.
    bool AcceptsExpression(RefId) const;
};

const char *BadScript(const EditScript &, const TermRef &target);

bool BytesSurvive(std::string_view src, uint32_t begin, uint32_t end, const EditScript &);

// Require a matching value occurrence within the target.
bool Survives(const Loaded &, std::string_view src, const TermRef &d, const TermRef &target, const EditScript &);

// Return the first ref losing required bytes, excluding the rebuilt path and dropped subtree.
RefId LostBytes(const Loaded &, std::string_view src, RefId target, std::span<const uint32_t> path, RefId dropped, const EditScript &);

// Bound full-file reparsing to sampled refs.
constexpr size_t ReparseBudget = 40;

// What a check found in one file, or in all of them.
struct Sweep {
    std::vector<std::string> Failures;
    size_t A = 0, B = 0, Skipped = 0;
};

// Count comments skipped while checking re-emission.
bool CommentsSalvaged(const Loaded &, const CorpusFile &, const EditScript &, size_t &seen);

inline void Report(const Sweep &all, const std::string &counts) {
    for (const std::string &failure : all.Failures) FAIL_CHECK(failure);
    MESSAGE(counts, ", skipping ", all.Skipped, " generated");
}

// Run body for each corpus file across available cores.
template<class Body> Sweep SweepFiles(Body body) {
    Sweep all;
    for (Sweep &file : MapEach<Sweep>(WholeCorpus(), [&body](const CorpusFile &f) {
             Sweep sw;
             if (IsGeneratedOutlier(f.Relative)) sw.Skipped = 1;
             else if (Loaded l(f); l.R.Diags.empty()) body(f, l, sw);
             return sw;
         })) {
        all.Failures.append_range(std::move(file.Failures));
        all.A += file.A, all.B += file.B, all.Skipped += file.Skipped;
    }
    return all;
}

} // namespace faustlens::test
