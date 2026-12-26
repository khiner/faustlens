// Soundfile storage follows the reference runtime layout.
#pragma once

#include "signal/Plan.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace faustlens {

struct Soundfile {
    static constexpr uint32_t Parts = 256;
    static constexpr int32_t EmptyFrames = 1024, EmptyRate = 44100;

    std::vector<std::vector<double>> Owned;
    // Alias additional channels as c % owned.size().
    std::vector<const double *> Channel;
    std::array<int32_t, Parts> Length{}, Rate{}, Offset{};

    // Clamp every index, which a program can compute.
    int32_t LengthOf(uint32_t part) const { return Length[std::min(part, Parts - 1)]; }
    int32_t RateOf(uint32_t part) const { return Rate[std::min(part, Parts - 1)]; }
    double At(uint32_t channel, uint32_t part, uint32_t frame) const {
        const uint32_t at = uint32_t(Offset[std::min(part, Parts - 1)]) + frame;
        return Channel[std::min(channel, uint32_t(Channel.size()) - 1)][std::min<size_t>(at, Owned[0].size() - 1)];
    }
};

struct SoundfileReader {
    void *Context{nullptr};
    // Return false to substitute silence for a part; the context remains caller-owned.
    bool (*Read)(void *, const std::string &url, uint32_t part, std::vector<std::vector<double>> &channels, int32_t &rate){nullptr};
};

// Return a non-null soundfile, using silent defaults when decoding fails.
std::unique_ptr<Soundfile> LoadSoundfile(const SoundfileDesc &, SoundfileReader *, uint32_t &unresolved);

} // namespace faustlens
