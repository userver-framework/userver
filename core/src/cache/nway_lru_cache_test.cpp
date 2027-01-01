#include <cstddef>

#include <userver/cache/nway_lru_cache.hpp>
#include <userver/utest/utest.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

struct CountingHash {
    static inline std::size_t calls = 0;

    std::size_t operator()(int value) const noexcept {
        ++calls;
        return std::hash<int>{}(value);
    }
};

}  // namespace

using Cache = cache::NWayLRU<int, int>;

UTEST(NWayLRU, Ctr) {
    UEXPECT_NO_THROW(Cache(1, 10));
    UEXPECT_NO_THROW(Cache(10, 10));
    UEXPECT_THROW(Cache(0, 10), std::logic_error);
}

UTEST(NWayLRU, Set) {
    /// [NWayLRU basic]
    cache::NWayLRU<int, std::string> cache(1, 1);
    EXPECT_EQ(0, cache.GetSize());

    cache.Put(1, "1");
    EXPECT_EQ(1, cache.GetSize());

    cache.Put(2, "2");
    EXPECT_EQ("2", cache.Get(2));
    EXPECT_EQ(1, cache.GetSize());
    EXPECT_FALSE(cache.Get(1).has_value());
    /// [NWayLRU basic]
}

UTEST(NWayLRU, GetExpired) {
    Cache cache(1, 2);
    cache.Put(1, 1);
    cache.Put(2, 2);

    EXPECT_EQ(1, cache.Get(1));
    EXPECT_EQ(2, cache.GetSize());

    EXPECT_FALSE(cache.Get(1, [](int) { return false; }).has_value());
    EXPECT_EQ(1, cache.GetSize());

    EXPECT_FALSE(cache.Get(2, [](int) { return false; }).has_value());
    EXPECT_EQ(0, cache.GetSize());

    EXPECT_FALSE(cache.Get(1).has_value());
    EXPECT_EQ(0, cache.GetSize());
}

UTEST(NWayLRU, SetMultipleWays) {
    Cache cache(2, 1);
    cache.Put(1, 1);
    cache.Put(2, 2);

    EXPECT_EQ(2, cache.GetSize());
    EXPECT_EQ(2, cache.Get(2));
    EXPECT_EQ(1, cache.Get(1));
}

UTEST(NWayLRU, HashCombine) {
    for (const auto seed : std::vector<std::size_t>{0, 1, 7, 42, 100, 1000}) {
        /// @note: checking for seed used in way selection to not be equal after
        /// hash_combine
        auto new_seed = seed;
        boost::hash_combine(new_seed, 0);
        EXPECT_NE(seed, new_seed);
    }
}

UTEST(NWayLRU, ReusesKeyHash) {
    cache::NWayLRU<int, int, CountingHash> cache(4, 4);

    CountingHash::calls = 0;
    cache.Put(1, 42);
    EXPECT_EQ(CountingHash::calls, 1u);

    CountingHash::calls = 0;
    ASSERT_TRUE(cache.Get(1).has_value());
    EXPECT_EQ(CountingHash::calls, 1u);

    CountingHash::calls = 0;
    EXPECT_EQ(cache.GetOr(1, 0), 42);
    EXPECT_EQ(CountingHash::calls, 1u);

    CountingHash::calls = 0;
    EXPECT_FALSE(cache.Get(1, [](int) { return false; }).has_value());
    EXPECT_EQ(CountingHash::calls, 1u);

    CountingHash::calls = 0;
    cache.Put(2, 7);
    EXPECT_EQ(CountingHash::calls, 1u);

    CountingHash::calls = 0;
    cache.InvalidateByKey(2);
    EXPECT_EQ(CountingHash::calls, 1u);
}

USERVER_NAMESPACE_END
