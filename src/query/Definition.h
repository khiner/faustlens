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

// `import` puts the definitions of a file into the scope of the import statement, so an imported file can use what the importing file defines.
// A query that is given `program`, the main file of the program, looks up an identifier of an imported file in that file first,
// and then around each statement that imports it. Without `program`, a query only looks in the file itself.

// A function stands for its body, however many lambdas write it.

// Return the body a file gives a name, in its own definitions or in those it imports.
std::expected<Place, const char *> DefinitionOf(Session &, const std::string &path, std::string_view name);

// Return the body that a name, a member, a call or a component stands for.
std::expected<Place, const char *> DefinitionOf(Session &, Place, const ParsedFile *program = nullptr);

// Return the expressions that make up a stage: the definition it names, or else its operands.
std::expected<std::vector<Place>, const char *> Inside(Session &, Place, const ParsedFile *program = nullptr);

// Return what an expression written at a place can name, in the order of the names:
// each definition in scope as its head is written, such as `lowpass(N,fc)`, each parameter around the place, and each keyword.
// After a qualifier, such as `fi` or `a.b`, return the members of what the qualifier names there instead.
// A keyword that is written as a call has a head too: `hslider("label", init, min, max, step)`.
// With a prefix, return only the names that begin with it.
std::vector<std::string> NamesAt(Session &, Place, std::string_view qualifier = {}, std::string_view prefix = {}, const ParsedFile *program = nullptr);

// Return what the libraries and environments in scope at a place define themselves, each written from the place, such as `fi.lowpass(N,fc)`,
// in the order of the names after the dot. With a prefix, return only those whose name after the dot begins with it.
std::vector<std::string> MembersAt(Session &, Place, std::string_view prefix = {}, const ParsedFile *program = nullptr);

// Return where text written for a place uses a name that is undefined there.
std::vector<Span> UndefinedIn(Session &, Place, std::string_view text, const ParsedFile *program = nullptr);
// Return where a file uses an undefined name. A name does not count as undefined where its definition could be unknown:
// in a file with an unreadable item, and after an import of such a file or of a missing file.
std::vector<Span> UndefinedIn(Session &, const ParsedFile &, const ParsedFile *program = nullptr);

// Return the expression that a cursor in a file is at: the one that the token before the cursor is part of, or the operand that follows that token.
// Nothing when no token is before the cursor.
Place AtCursor(const ParsedFile &, uint32_t cursor);
// Return whether an expression is written where names are used: not in a parameter, which binds its names, and not in an unreadable item.
bool UsesNames(const Terms &, Place);

} // namespace faustlens
