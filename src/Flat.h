// Open-addressing hash tables over dense storage.
// Iteration follows insertion order, so no result can depend on hash values or table sizes.
#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace faustlens {

constexpr uint64_t Mix(uint64_t h, uint64_t x) { return h ^ (x + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2)); }

// Find ids by hash. The caller stores the values that the ids name, and compares them.
struct HashIndex {
    static constexpr uint32_t None = 0xFFFFFFFFu;

    // Return the first inserted id with this hash that satisfies same, or None.
    template<class Same> uint32_t Find(uint64_t hash, Same same) const {
        if (Slots.empty()) return None;
        const uint32_t tag = TagOf(hash);
        for (size_t at = tag & Mask();; at = (at + 1) & Mask()) {
            const Slot slot = Slots[at];
            if (slot.Id == None || (slot.Tag == tag && same(slot.Id))) return slot.Id;
        }
    }

    void Insert(uint64_t hash, uint32_t id) {
        if ((Count + 1) * 2 > Slots.size()) Grow();
        Put({TagOf(hash), id});
        ++Count;
    }

private:
    // The tag also gives the slot, so growing needs no hashes.
    struct Slot {
        uint32_t Tag = 0, Id = None;
    };

    std::vector<Slot> Slots; // a power of two, at most half full
    size_t Count = 0;

    // Spread small integer keys over the high bits.
    static uint32_t TagOf(uint64_t hash) { return uint32_t(((hash ^ (hash >> 32)) * 0x9E3779B97F4A7C15ull) >> 32); }
    size_t Mask() const { return Slots.size() - 1; }
    void Grow() {
        const std::vector<Slot> old = std::exchange(Slots, std::vector<Slot>(Slots.empty() ? 16 : Slots.size() * 2));
        if (old.empty()) return;
        // Copy from an empty slot onwards, so no run is split and equal hashes keep their order.
        size_t start = 0;
        while (old[start].Id != None) ++start;
        for (size_t i = 0; i < old.size(); ++i)
            if (const Slot slot = old[(start + i) & (old.size() - 1)]; slot.Id != None) Put(slot);
    }
    void Put(Slot slot) {
        size_t at = slot.Tag & Mask();
        while (Slots[at].Id != None) at = (at + 1) & Mask();
        Slots[at] = slot;
    }
};

// Map integer keys to values. Inserting invalidates references to values.
template<class K, class V> struct FlatMap {
    std::vector<std::pair<K, V>> Items;
    HashIndex Index;

    auto begin(this auto &self) { return self.Items.begin(); }
    auto end(this auto &self) { return self.Items.end(); }
    size_t size() const { return Items.size(); }
    bool empty() const { return Items.empty(); }

    // Return the value or null.
    auto *Find(this auto &self, K key) {
        const uint32_t at = self.Index.Find(uint64_t(key), [&](uint32_t i) { return self.Items[i].first == key; });
        return at == HashIndex::None ? nullptr : &self.Items[at].second;
    }
    bool contains(K key) const { return Find(key) != nullptr; }

    // Return the value and whether it was inserted.
    template<class... Args> std::pair<V *, bool> Insert(K key, Args &&...args) {
        if (V *found = Find(key)) return {found, false};
        Index.Insert(uint64_t(key), uint32_t(Items.size()));
        Items.emplace_back(key, V(std::forward<Args>(args)...));
        return {&Items.back().second, true};
    }
    V &operator[](K key) { return *Insert(key).first; }
};

template<class K> struct FlatSet {
    std::vector<K> Items;
    HashIndex Index;

    FlatSet() = default;
    FlatSet(auto first, auto last) {
        for (; first != last; ++first) Insert(*first);
    }

    auto begin() const { return Items.begin(); }
    auto end() const { return Items.end(); }
    size_t size() const { return Items.size(); }
    bool contains(K key) const {
        return Index.Find(uint64_t(key), [&](uint32_t i) { return Items[i] == key; }) != HashIndex::None;
    }
    // Return whether the key was inserted.
    bool Insert(K key) {
        if (contains(key)) return false;
        Index.Insert(uint64_t(key), uint32_t(Items.size()));
        Items.push_back(key);
        return true;
    }
};

} // namespace faustlens
