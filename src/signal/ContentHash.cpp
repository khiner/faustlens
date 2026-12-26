#include "signal/ContentHash.h"

#include <algorithm>

namespace faustlens {

namespace {

constexpr uint64_t Seed = 0xB5026F5AA96619E9ull;
// Hash recursive self-references with a canonical marker.
constexpr uint64_t SelfMarker = 0xD1B54A32D192ED03ull;

uint64_t Bytes(uint64_t h, std::string_view text) {
    h = Mix(h, text.size());
    for (const char c : text) h = Mix(h, uint8_t(c));
    return h;
}

} // namespace

uint64_t ContentHasher::operator()(SigId id) {
    // The arena can have grown since the last call.
    if (Known.size() < S.Size()) {
        Content.resize(S.Size(), 0);
        Known.resize(S.Size(), 0);
    }
    return Of(id).H;
}

ContentHasher::Hashed ContentHasher::Of(SigId id) {
    if (Known[id]) return {Content[id], Free};
    if (!Local.empty())
        if (const Hashed *known = Local.back().Find(id)) return *known;
    const bool group = S.KindOf(id) == SigKind::Rec;
    const size_t depth = Open.size();
    if (group) {
        // Hash a reference to an open group by binder depth.
        for (size_t i = depth; i-- > 0;)
            if (Open[i] == id) return {Mix(SelfMarker, depth - 1 - i), i};
        Open.push_back(id);
        Local.emplace_back();
    }
    Hashed h = Fold(id);
    if (group) {
        Local.pop_back();
        Open.pop_back();
        if (h.Ref >= depth) h.Ref = Free;
    }
    if (h.Ref == Free) {
        Content[id] = h.H;
        Known[id] = 1;
    } else if (!Local.empty()) {
        Local.back()[id] = h;
    }
    return h;
}

ContentHasher::Hashed ContentHasher::Fold(SigId id) {
    const Node &n = S.Get(id);
    const SigKind k = SigKind(n.Kind);
    uint64_t h = Mix(Seed, n.Kind);
    h = Mix(h, n.Form);
    size_t ref = Free;
    if ((k == SigKind::Prefix || k == SigKind::WRTbl) && n.Aux == 1) {
        // Hash state origin content so allocation order does not affect identity.
        const Hashed origin = Of(n.Payload);
        h = Mix(Mix(h, n.Aux), origin.H);
        ref = origin.Ref;
    } else if (k == SigKind::Waveform) {
        // Hash waveform samples from the side table.
        for (const double v : S.WaveformAt(n.Aux)) h = Mix(h, BitsOf(v));
    } else if (IsLabelled(k) || k == SigKind::FConst || k == SigKind::FVar || k == SigKind::FFun) {
        // Hash interned text by content; Soundfile Aux stores a channel count.
        h = Bytes(h, S.Str(n.Payload));
        if (k == SigKind::Soundfile) h = Mix(h, n.Aux);
        if (k == SigKind::FFun) h = Bytes(h, S.Str(n.Aux));
    } else {
        h = Mix(h, n.Payload);
        h = Mix(h, n.Aux);
    }
    for (const SigId c : S.Children(id)) {
        const Hashed ch = Of(c);
        h = Mix(h, ch.H);
        ref = std::min(ref, ch.Ref);
    }
    return {h, ref};
}

} // namespace faustlens
