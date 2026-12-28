// Find where the source writes what an expression stands for.
#pragma once

#include "files/Session.h"
#include "query/Source.h"

#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace faustlens {

// One expression of a parsed file, valid until the file is parsed again.
struct Place {
    const ParsedFile *File = nullptr;
    RefId Ref = NoRef;

    explicit operator bool() const { return File != nullptr; }
    bool operator==(const Place &) const = default;

    const TermRef &Source() const { return File->Refs.Refs[Ref]; }
    ValueId Term() const { return Source().ValueId; }
    Place Child(size_t i) const { return {File, File->Refs.Children(Ref)[i]}; }
};

// Names resolve as they do in evaluation, but by where they are written, so a definition reads the same from every call.
// Refusals are user-facing.

// A function stands for its body, however many lambdas write it.

// Return the body a file gives a name, in its own definitions or in those it imports.
std::expected<Place, const char *> DefinitionOf(Session &, const std::string &path, std::string_view name);

// Return the body that a name, a member, a call or a component stands for.
std::expected<Place, const char *> DefinitionOf(Session &, Place);

// Return the expressions that make up a stage: the definition it names, or else its operands.
std::expected<std::vector<Place>, const char *> Inside(Session &, Place);

// Return what an expression written at a place can name, in the order of the names:
// each definition in scope as its head is written, such as `lowpass(N,fc)`, each parameter around the place, and each keyword.
// After a qualifier, such as `fi` or `a.b`, return the members of what the qualifier names there instead.
// A keyword that is written as a call has a head too: `hslider("label", init, min, max, step)`.
std::vector<std::string> NamesAt(Session &, Place, std::string_view qualifier = {});

// Return what the libraries and environments in scope at a place define themselves, each written from the place, such as `fi.lowpass(N,fc)`,
// in the order of the names after the dot.
std::vector<std::string> MembersAt(Session &, Place);

// Return where text written for a place uses a name that nothing defines there.
std::vector<Span> UndefinedIn(Session &, Place, std::string_view text);

} // namespace faustlens
