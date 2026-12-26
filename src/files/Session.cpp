#include "files/Session.h"

#include <algorithm>

namespace faustlens {

void Session::SetBuffer(const std::string &path, std::string text) {
    ++Revision;
    Vfs.SetBuffer(path, std::move(text));
    if (const auto it = Files.find(path); it != Files.end()) it->second.Fresh = false;
}

void Session::ClearBuffer(const std::string &path) {
    ++Revision;
    Vfs.ClearBuffer(path);
    if (const auto it = Files.find(path); it != Files.end()) it->second.Fresh = false;
}

void Session::Touch(const std::string &path) {
    ++Revision;
    Vfs.Forget(path);
    if (const auto it = Files.find(path); it != Files.end()) it->second.Fresh = false;
}

void Session::AddSearchPath(std::filesystem::path p) {
    ++Revision;
    Vfs.AddSearchPath(std::move(p));
}

const ParsedFile &Session::TermsOf(const std::string &path) {
    Entry &e = Files[path];
    if (e.Fresh) return e.File;
    const StrId file = Terms.InternStr(path);
    e.File = {};
    e.File.Path = path;
    if (const auto text = Vfs.Read(path)) {
        e.File.Text = std::string(*text);
        static_cast<ParseResult &>(e.File) = Parse(Terms, e.File.Text, file);
        e.Fresh = true;
    } else {
        // Leave the entry stale to retry the read.
        e.File.Diags.push_back({.Code = Code::ResReadError, .File = file, .Payload = path});
    }
    return e.File;
}

std::optional<std::string> Session::Resolve(const std::string &spec, const std::string &importer) const {
    return Vfs.Resolve(spec, importer).transform([](Resolved r) { return std::move(r.Key); });
}

bool Session::Unchanged(const Inputs &inputs) {
    return std::ranges::all_of(inputs.Files, [this](const auto &file) { return TermsOf(file.first).Root == file.second; }) &&
        std::ranges::all_of(inputs.Targets, [this](const auto &target) { return Resolve(target.first.second, target.first.first) == target.second; });
}

std::vector<std::string> Session::Parsed() const {
    std::vector<std::string> out;
    for (const auto &[path, _] : Files) out.push_back(path);
    return out;
}

} // namespace faustlens
