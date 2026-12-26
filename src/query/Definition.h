// Find where the source writes what an expression stands for.
#pragma once

#include "files/Session.h"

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

} // namespace faustlens
