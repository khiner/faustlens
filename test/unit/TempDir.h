#pragma once

#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

namespace faustlens::test {

// An empty directory that lasts as long as this does.
struct TempDir {
    std::filesystem::path Path;

    explicit TempDir(std::string_view name) : Path(std::filesystem::weakly_canonical(std::filesystem::temp_directory_path()) / name) {
        std::filesystem::remove_all(Path);
        std::filesystem::create_directories(Path);
    }
    ~TempDir() { std::filesystem::remove_all(Path); }
    TempDir(const TempDir &) = delete;
    TempDir &operator=(const TempDir &) = delete;

    // Write a file, and return its path.
    std::string Write(std::string_view name, std::string_view text) const {
        const auto path = Path / name;
        std::filesystem::create_directories(path.parent_path());
        std::ofstream(path, std::ios::binary) << text;
        return path.string();
    }
};

} // namespace faustlens::test
