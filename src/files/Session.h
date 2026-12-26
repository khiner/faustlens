// The files being edited. Only their text and parses outlive a compile.
#pragma once

#include "files/Vfs.h"
#include "syntax/Parser.h"

#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace faustlens {

struct ParsedFile : ParseResult {
    std::string Path;
    std::string Text; // the bytes the spans address
};

// Every parsed value and resolved path that a compile read.
// Compiling the same root again from equal inputs gives an equal program.
struct Inputs {
    std::map<std::string, ValueId> Files; // NoTerm for an unreadable file
    std::map<std::pair<std::string, std::string>, std::optional<std::string>> Targets; // (importer, spec) to path
};

struct Session {
    struct Entry {
        ParsedFile File;
        bool Fresh = false;
    };

    Vfs Vfs;
    Terms Terms;
    std::map<std::string, Entry> Files;
    uint64_t Revision = 1; // incremented on input writes

    void SetBuffer(const std::string &path, std::string text);
    void ClearBuffer(const std::string &path);
    // Notify a disk change for a file without a buffer.
    void Touch(const std::string &path);
    void AddSearchPath(std::filesystem::path);

    // Parse the file if it changed. Later calls update the returned file in place.
    const ParsedFile &TermsOf(const std::string &path);
    std::optional<std::string> Resolve(const std::string &spec, const std::string &importer) const;

    // Return whether compiling from these inputs again would read the same values.
    // Layout and comments are not part of a parsed value.
    bool Unchanged(const Inputs &);

    // Return every previously parsed file for watching, including files outside the current import closure.
    std::vector<std::string> Parsed() const;
};

} // namespace faustlens
