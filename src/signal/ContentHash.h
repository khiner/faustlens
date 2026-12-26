#pragma once

#include "signal/Signal.h"

namespace faustlens {

// Identify signals across arenas by hashing what they compute instead of their ids, each once.
struct ContentHasher {
    explicit ContentHasher(const Signals &s) : S(s) {}

    uint64_t operator()(SigId);

private:
    static constexpr size_t Free = size_t(-1);
    // Track the shallowest referenced open group, or Free.
    struct Hashed {
        uint64_t H = 0;
        size_t Ref = Free;
    };

    const Signals &S;
    std::vector<uint64_t> Content; // by id, for nodes that reach no open group
    std::vector<uint8_t> Known;
    std::vector<SigId> Open;
    std::vector<FlatMap<SigId, Hashed>> Local; // the remaining nodes, by open group

    Hashed Of(SigId);
    Hashed Fold(SigId);
};

} // namespace faustlens
