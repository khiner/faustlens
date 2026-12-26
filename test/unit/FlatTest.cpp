#include "Flat.h"

#include "doctest.h"

using namespace faustlens;

TEST_CASE("unit/flat: equal hashes are told apart and found in insertion order") {
    HashIndex index;
    const auto odd = [](uint32_t id) { return id % 2 == 1; };
    CHECK(index.Find(7, odd) == HashIndex::None);
    for (uint32_t id = 0; id < 100; ++id) index.Insert(7, id);
    CHECK(index.Find(7, odd) == 1);
    CHECK(index.Find(7, [](uint32_t id) { return id == 99; }) == 99);
    CHECK(index.Find(7, [](uint32_t) { return false; }) == HashIndex::None);
    CHECK(index.Find(8, odd) == HashIndex::None);

    // Runs that wrap past the end of the table keep their order when it grows.
    for (uint64_t hash = 0; hash < 200; ++hash) {
        HashIndex wrapped;
        for (uint32_t id = 0; id < 40; ++id) {
            wrapped.Insert(hash, id);
            CHECK(wrapped.Find(hash, [](uint32_t) { return true; }) == 0);
        }
    }
}

TEST_CASE("unit/flat: maps and sets keep their contents and order as they grow") {
    FlatMap<uint64_t, uint32_t> map;
    FlatSet<uint32_t> set;
    // Keys that differ only in their high or low bits.
    const auto key = [](uint32_t i) { return i % 2 ? uint64_t(i) << 40 : uint64_t(i); };
    for (uint32_t i = 0; i < 5000; ++i) {
        CHECK(!map.Find(key(i)));
        map[key(i)] = i;
        CHECK(set.Insert(i * 3));
        CHECK(!set.Insert(i * 3));
    }
    CHECK(map.size() == 5000);
    CHECK(set.size() == 5000);
    uint32_t next = 0;
    for (const auto &[k, v] : map) {
        CHECK(k == key(next));
        CHECK(v == next++);
        CHECK(*map.Find(k) == v);
    }
    CHECK(!map.Insert(key(3), 0).second);
    CHECK(map[key(3)] == 3);
    CHECK(set.contains(3));
    CHECK(!set.contains(4));
}
