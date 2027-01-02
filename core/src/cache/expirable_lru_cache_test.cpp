#include <cstddef>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include <userver/utest/utest.hpp>

#include <userver/cache/impl/cache_backend.hpp>
#include <userver/cache/expirable_lru_cache.hpp>
#include <userver/cache/nway_lru_cache.hpp>
#include <userver/dump/operations_mock.hpp>
#include <userver/engine/async.hpp>
#include <userver/engine/single_use_event.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/utils/mock_now.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

using SimpleCacheKey = std::string;
using SimpleCacheValue = int;
using SimpleCache = cache::ExpirableLruCache<SimpleCacheKey, SimpleCacheValue>;
using SimpleWrapper = cache::LruCacheWrapper<SimpleCacheKey, SimpleCacheValue>;

template <typename Key, typename StoredValue, typename Hash, typename Equal>
class NoDumpCacheBackend final {
    using Storage = cache::NWayLRU<Key, StoredValue, Hash, Equal>;

public:
    using KeyLock = typename Storage::KeyLock;
    using Components = typename Storage::Components;

    NoDumpCacheBackend(size_t ways, size_t way_size, const Hash& hash, const Equal& equal)
        : storage_(ways, way_size, hash, equal) {}

    KeyLock LockKey(const Key& key) { return storage_.LockKey(key); }

    std::optional<StoredValue> Get(const Key& key) { return storage_.Get(key); }

    void Put(const Key& key, StoredValue value) { storage_.Put(key, std::move(value)); }

    void Invalidate() { storage_.Invalidate(); }

    void InvalidateByKey(const Key& key) { storage_.InvalidateByKey(key); }

    size_t GetSize() const { return storage_.GetSize(); }

    void UpdateWaySize(size_t way_size) { storage_.UpdateWaySize(way_size); }

private:
    Storage storage_;
};

using PluggableCache = cache::ExpirableCache<int, int, NoDumpCacheBackend>;
static_assert(cache::impl::CacheBackend<
              typename PluggableCache::BackendType,
              int,
              cache::impl::ExpirableValue<int>,
              std::hash<int>,
              std::equal_to<int>>);
static_assert(!PluggableCache::kBackendSupportsDump);

void WriteAndReadFromDump(SimpleCache& cache) {
    const auto cache_size_before = cache.GetSizeApproximate();
    dump::MockWriter writer;
    cache.Write(writer);
    writer.Finish();

    cache.Invalidate();

    dump::MockReader reader(std::move(writer).Extract());
    cache.Read(reader);
    reader.Finish();
    EXPECT_EQ(cache_size_before, cache.GetSizeApproximate());
}

void EngineYield() {
    engine::Yield();
    engine::Yield();
}

class Counter {
public:
    Counter(int value) : value_(value) {}

    Counter() : Counter(0) {}

    void Flush() { value_ = 0; }

    bool operator==(const Counter& other) const { return value_ == other.value_; }

    Counter& operator++() {
        value_++;
        return *this;
    }

    static const Counter& Zero() {
        static const Counter kCounter(0);
        return kCounter;
    }

    static const Counter& One() {
        static const Counter kCounter(1);
        return kCounter;
    }

private:
    std::atomic<int> value_;
};

std::function<SimpleCacheValue(SimpleCacheKey)> UpdateNever() {
    return [](SimpleCacheKey) -> SimpleCacheValue {
        ADD_FAILURE() << "Call of 'Update' should never happen";
        return 0;
    };
}

std::function<SimpleCacheValue(SimpleCacheKey)> UpdateValue(std::shared_ptr<Counter> counter, SimpleCacheValue value) {
    return [counter = std::move(counter), value = std::move(value)](SimpleCacheKey) {
        ++(*counter);
        return value;
    };
}

SimpleCache CreateSimpleCache() { return SimpleCache(1, 1); }

std::shared_ptr<SimpleCache> CreateSimpleCachePtr() { return std::make_shared<SimpleCache>(1, 1); }

}  // namespace

UTEST(ExpirableLruCache, BackendCanBeReplaced) {
    PluggableCache cache(1, 2);

    cache.Put(1, 42);
    EXPECT_EQ(42, cache.Get(1, [](int) { return 0; }));
}

UTEST(ExpirableLruCache, Hit) {
    auto counter = std::make_shared<Counter>();

    auto cache = CreateSimpleCache();
    const SimpleCacheKey key = "my-key";

    counter->Flush();
    EXPECT_EQ(1, cache.Get(key, UpdateValue(counter, 1)));
    EXPECT_EQ(Counter::One(), *counter);

    WriteAndReadFromDump(cache);

    EXPECT_EQ(1, cache.Get(key, UpdateNever()));
}

UTEST(ExpirableLruCache, ConcurrentGetsRefreshExpiredValueOnce) {
    auto cache = CreateSimpleCache();
    cache.SetMaxLifetime(std::chrono::seconds{1});
    utils::datetime::MockNowSet(std::chrono::system_clock::now());
    cache.Put("key", 0);
    utils::datetime::MockSleep(std::chrono::seconds{2});
    engine::SingleUseEvent loading;
    engine::SingleUseEvent finish;
    auto owner = engine::AsyncNoTracing([&] {
        return cache.Get("key", [&](const auto&) {
            loading.Send();
            finish.Wait();
            return 1;
        });
    });
    loading.Wait();

    engine::SingleUseEvent started;
    auto waiter = engine::AsyncNoTracing([&] {
        started.Send();
        return cache.Get("key", UpdateNever());
    });
    started.Wait();
    EXPECT_FALSE(waiter.IsFinished());

    EXPECT_EQ(2, cache.GetStatistics().total.stale.Load().value);
    // Evicting or invalidating the old entry must not release the updating key.
    EXPECT_EQ(2, cache.Get("other", [](const auto&) { return 2; }));
    cache.Put("key", 3);
    EXPECT_EQ(3, cache.GetOptionalNoUpdate("key"));
    cache.Invalidate();

    finish.Send();
    EXPECT_EQ(1, owner.Get());
    EXPECT_EQ(1, waiter.Get());
}

UTEST(ExpirableLruCache, WaiterLoadsAfterSkipCache) {
    auto cache = CreateSimpleCache();
    engine::SingleUseEvent loading;
    engine::SingleUseEvent finish;
    auto owner = engine::AsyncNoTracing([&] {
        return cache.Get(
            "key",
            [&](const auto&) {
                loading.Send();
                finish.Wait();
                return 1;
            },
            SimpleCache::ReadMode::kSkipCache
        );
    });
    loading.Wait();
    engine::SingleUseEvent started;
    auto waiter = engine::AsyncNoTracing([&] {
        started.Send();
        return cache.Get("key", [](const auto&) { return 2; });
    });
    started.Wait();
    EXPECT_FALSE(waiter.IsFinished());
    finish.Send();
    EXPECT_EQ(1, owner.Get());
    EXPECT_EQ(2, waiter.Get());
}

UTEST(ExpirableLruCache, FailedLoaderReleasesKey) {
    auto cache = CreateSimpleCache();
    UEXPECT_THROW(
        cache.Get("key", [](const auto&) -> int { throw std::runtime_error("load failed"); }),
        std::runtime_error
    );
    EXPECT_EQ(2, cache.Get("key", [](const auto&) { return 2; }));
}

UTEST(ExpirableLruCache, ConditionalInvalidationWaitsForRefresh) {
    auto cache = CreateSimpleCache();
    engine::SingleUseEvent refreshing;
    engine::SingleUseEvent finish;
    cache.Put("key", 1);
    cache.UpdateInBackground("key", [&](const auto&) {
        refreshing.Send();
        finish.Wait();
        return 2;
    });
    refreshing.Wait();
    EXPECT_EQ(1, cache.Get("key", UpdateNever()));

    engine::SingleUseEvent started;
    auto invalidate = engine::AsyncNoTracing([&] {
        started.Send();
        cache.InvalidateByKeyIf("key", [&](int value) {
            EXPECT_EQ(value, cache.GetOptionalNoUpdate("key"));
            return value == 2;
        });
    });
    started.Wait();
    EXPECT_FALSE(invalidate.IsFinished());
    finish.Send();
    invalidate.Get();
    EXPECT_FALSE(cache.GetOptionalNoUpdate("key"));
}

UTEST(ExpirableLruCache, HitOptional) {
    auto counter = std::make_shared<Counter>();

    auto cache = CreateSimpleCache();
    const SimpleCacheKey key = "my-key";

    EXPECT_EQ(std::nullopt, cache.GetOptional(key, UpdateNever()));

    counter->Flush();
    EXPECT_EQ(1, cache.Get(key, UpdateValue(counter, 1)));
    EXPECT_EQ(Counter::One(), *counter);

    WriteAndReadFromDump(cache);

    EXPECT_EQ(std::make_optional(1), cache.GetOptional(key, UpdateNever()));
}

UTEST(ExpirableLruCache, HitOptionalUnexpirable) {
    auto counter = std::make_shared<Counter>();

    auto cache = CreateSimpleCache();
    cache.SetMaxLifetime(std::chrono::seconds(2));
    const SimpleCacheKey key = "my-key";

    utils::datetime::MockNowSet(std::chrono::system_clock::now());
    counter->Flush();

    cache.Put(key, 1);
    WriteAndReadFromDump(cache);

    for (int i = 0; i < 10; i++) {
        utils::datetime::MockSleep(std::chrono::seconds(10));
        EXPECT_EQ(1, cache.GetOptionalUnexpirable(key));
    }
}

UTEST(ExpirableLruCache, HitOptionalUnexpirableWithUpdate) {
    auto counter = std::make_shared<Counter>();

    auto cache = CreateSimpleCache();
    cache.SetMaxLifetime(std::chrono::seconds(2));
    cache.SetBackgroundUpdate(cache::BackgroundUpdateMode::kEnabled);
    const SimpleCacheKey key = "my-key";

    utils::datetime::MockNowSet(std::chrono::system_clock::now());
    counter->Flush();

    cache.Put(key, 1);
    WriteAndReadFromDump(cache);
    utils::datetime::MockSleep(std::chrono::seconds(3));
    EXPECT_EQ(1, cache.GetOptionalUnexpirableWithUpdate(key, UpdateValue(counter, 2)));

    EngineYield();

    EXPECT_EQ(2, cache.GetOptionalUnexpirableWithUpdate(key, UpdateValue(counter, 2)));
}

UTEST(ExpirableLruCache, HitOptionalNoUpdate) {
    auto counter = std::make_shared<Counter>();

    auto cache = CreateSimpleCache();
    cache.SetMaxLifetime(std::chrono::seconds(2));
    const SimpleCacheKey key = "my-key";

    utils::datetime::MockNowSet(std::chrono::system_clock::now());
    counter->Flush();

    cache.Put(key, 1);
    EXPECT_EQ(1, cache.GetOptionalNoUpdate(key));

    utils::datetime::MockSleep(std::chrono::seconds(1));

    EXPECT_EQ(1, cache.GetOptionalNoUpdate(key));

    utils::datetime::MockSleep(std::chrono::seconds(1));

    EXPECT_EQ(1, cache.GetOptionalNoUpdate(key));

    utils::datetime::MockSleep(std::chrono::seconds(1));

    EXPECT_EQ(std::nullopt, cache.GetOptionalNoUpdate(key));
}

UTEST(ExpirableLruCache, NoCache) {
    auto counter = std::make_shared<Counter>();

    auto cache = CreateSimpleCache();
    const auto read_mode = SimpleCache::ReadMode::kSkipCache;

    const SimpleCacheKey key = "my-key";

    counter->Flush();
    EXPECT_EQ(1, cache.Get(key, UpdateValue(counter, 1), read_mode));
    EXPECT_EQ(Counter::One(), *counter);

    WriteAndReadFromDump(cache);

    counter->Flush();
    EXPECT_EQ(2, cache.Get(key, UpdateValue(counter, 2), read_mode));
    EXPECT_EQ(Counter::One(), *counter);
}

UTEST(ExpirableLruCache, Expire) {
    auto counter = std::make_shared<Counter>();

    auto cache = CreateSimpleCache();
    cache.SetMaxLifetime(std::chrono::seconds(2));
    const SimpleCacheKey key = "my-key";

    utils::datetime::MockNowSet(std::chrono::system_clock::now());

    counter->Flush();
    EXPECT_EQ(1, cache.Get(key, UpdateValue(counter, 1)));
    EXPECT_EQ(Counter::One(), *counter);

    WriteAndReadFromDump(cache);

    EXPECT_EQ(1, cache.Get(key, UpdateNever()));

    utils::datetime::MockSleep(std::chrono::seconds(3));

    counter->Flush();
    EXPECT_EQ(2, cache.Get(key, UpdateValue(counter, 2)));
    EXPECT_EQ(Counter::One(), *counter);
}

UTEST(ExpirableLruCache, DumpAndChangeMaxLifetime) {
    auto counter = std::make_shared<Counter>();

    auto cache = CreateSimpleCache();
    cache.SetMaxLifetime(std::chrono::seconds(10));
    const SimpleCacheKey key = "my-key";

    utils::datetime::MockNowSet(std::chrono::system_clock::now());

    counter->Flush();
    EXPECT_EQ(1, cache.Get(key, UpdateValue(counter, 1)));
    EXPECT_EQ(Counter::One(), *counter);
    WriteAndReadFromDump(cache);

    EXPECT_EQ(1, cache.Get(key, UpdateNever()));

    cache.SetMaxLifetime(std::chrono::seconds(1));
    utils::datetime::MockSleep(std::chrono::seconds(2));
    counter->Flush();
    EXPECT_EQ(std::nullopt, cache.GetOptionalNoUpdate(key));
    EXPECT_EQ(Counter::Zero(), *counter);
}

UTEST(ExpirableLruCache, DefaultNoExpire) {
    auto counter = std::make_shared<Counter>();

    auto cache = CreateSimpleCache();
    const SimpleCacheKey key = "my-key";

    utils::datetime::MockNowSet(std::chrono::system_clock::now());

    counter->Flush();
    EXPECT_EQ(1, cache.Get(key, UpdateValue(counter, 1)));
    EXPECT_EQ(Counter::One(), *counter);

    WriteAndReadFromDump(cache);

    for (int i = 0; i < 10; i++) {
        utils::datetime::MockSleep(std::chrono::seconds(10));
        EXPECT_EQ(1, cache.Get(key, UpdateNever()));
    }
}

UTEST(ExpirableLruCache, InvalidateByKey) {
    auto counter = std::make_shared<Counter>();

    auto cache = CreateSimpleCache();
    const SimpleCacheKey key = "my-key";

    counter->Flush();
    EXPECT_EQ(1, cache.Get(key, UpdateValue(counter, 1)));
    EXPECT_EQ(Counter::One(), *counter);

    cache.InvalidateByKey(key);

    WriteAndReadFromDump(cache);

    counter->Flush();
    EXPECT_EQ(2, cache.Get(key, UpdateValue(counter, 2)));
    EXPECT_EQ(Counter::One(), *counter);
}

UTEST(ExpirableLruCache, InvalidateByKeyConditionalTrue) {
    auto counter = std::make_shared<Counter>();

    auto cache = CreateSimpleCache();
    const SimpleCacheKey key = "my-key";

    counter->Flush();
    EXPECT_EQ(1, cache.Get(key, UpdateValue(counter, 1)));
    EXPECT_EQ(Counter::One(), *counter);

    cache.InvalidateByKeyIf(key, [](const SimpleCacheValue&) -> bool { return true; });

    WriteAndReadFromDump(cache);

    counter->Flush();
    EXPECT_EQ(2, cache.Get(key, UpdateValue(counter, 2)));
    EXPECT_EQ(Counter::One(), *counter);
}

UTEST(ExpirableLruCache, InvalidateByKeyConditionalFalse) {
    auto counter = std::make_shared<Counter>();

    auto cache = CreateSimpleCache();
    const SimpleCacheKey key = "my-key";

    counter->Flush();
    EXPECT_EQ(1, cache.Get(key, UpdateValue(counter, 1)));
    EXPECT_EQ(Counter::One(), *counter);

    cache.InvalidateByKeyIf(key, [](const SimpleCacheValue&) -> bool { return false; });

    WriteAndReadFromDump(cache);

    // The old value should remain in the cache
    counter->Flush();
    EXPECT_EQ(1, cache.Get(key, UpdateValue(counter, 2)));
    EXPECT_EQ(Counter::Zero(), *counter);
}

UTEST(ExpirableLruCache, InvalidateByKeyConditionalExpired) {
    auto counter = std::make_shared<Counter>();

    auto cache = CreateSimpleCache();
    cache.SetMaxLifetime(std::chrono::seconds(2));
    const SimpleCacheKey key = "my-key";

    utils::datetime::MockNowSet(std::chrono::system_clock::now());

    EXPECT_EQ(1, cache.Get(key, UpdateValue(counter, 1)));
    EXPECT_EQ(Counter::One(), *counter);

    WriteAndReadFromDump(cache);

    EXPECT_EQ(1, cache.Get(key, UpdateNever()));

    utils::datetime::MockSleep(std::chrono::seconds(3));

    // The predicate should not be called as the value is expired
    counter->Flush();
    cache.InvalidateByKeyIf(key, [&counter](const SimpleCacheValue&) -> bool {
        ++(*counter);
        return true;
    });
    EXPECT_EQ(Counter::Zero(), *counter);
}

UTEST(ExpirableLruCache, BackgroundUpdate) {
    auto counter = std::make_shared<Counter>();

    auto cache = CreateSimpleCache();
    cache.SetMaxLifetime(std::chrono::seconds(3));
    cache.SetBackgroundUpdate(cache::BackgroundUpdateMode::kEnabled);

    const SimpleCacheKey key = "my-key";

    utils::datetime::MockNowSet(std::chrono::system_clock::now());

    counter->Flush();
    EXPECT_EQ(1, cache.Get(key, UpdateValue(counter, 1)));
    EXPECT_EQ(Counter::One(), *counter);

    WriteAndReadFromDump(cache);

    EXPECT_EQ(1, cache.Get(key, UpdateNever()));

    EngineYield();

    EXPECT_EQ(1, cache.Get(key, UpdateNever()));

    utils::datetime::MockSleep(std::chrono::seconds(2));

    counter->Flush();
    EXPECT_EQ(1, cache.Get(key, UpdateValue(counter, 2)));

    WriteAndReadFromDump(cache);
    EngineYield();

    EXPECT_EQ(Counter::One(), *counter);
    EXPECT_EQ(2, cache.Get(key, UpdateNever()));
}

UTEST(ExpirableLruCache, Example) {
    /// [Sample ExpirableLruCache]
    using Key = std::string;
    using Value = int;
    using Cache = cache::ExpirableLruCache<Key, Value>;

    Cache cache(/*ways*/ 1, /*way_size*/ 1);
    cache.SetMaxLifetime(std::chrono::seconds(3));  // by default not bounded

    utils::datetime::MockNowSet(std::chrono::system_clock::now());

    const Key key1 = "first-key";
    const Key key2 = "second-key";
    cache.Put(key1, 41);
    EXPECT_EQ(41, cache.GetOptionalNoUpdate(key1));
    cache.Put(key2, 42);
    EXPECT_EQ(std::nullopt, cache.GetOptionalNoUpdate(key1));
    EXPECT_EQ(42, cache.GetOptionalNoUpdate(key2));

    utils::datetime::MockSleep(std::chrono::seconds(2));
    EXPECT_EQ(42, cache.GetOptionalNoUpdate(key2));

    utils::datetime::MockSleep(std::chrono::seconds(2));
    EXPECT_EQ(std::nullopt, cache.GetOptionalNoUpdate(key2));
    /// [Sample ExpirableLruCache]
}

UTEST(LruCacheWrapper, Sample) {
    /// [Sample LruCacheWrapper]
    auto cache_ptr = std::make_shared<cache::ExpirableLruCache<std::string, int>>(1, 1);
    cache::LruCacheWrapper wrapper(cache_ptr, [](const std::string& /*key*/) {
        static std::atomic<int> counter{0};
        return ++counter;
    });

    const std::string key = "my-key";

    EXPECT_EQ(std::nullopt, wrapper.GetOptional(key));

    EXPECT_EQ(1, wrapper.Get(key));
    EXPECT_EQ(std::make_optional(1), wrapper.GetOptional(key));

    wrapper.InvalidateByKey(key);
    EXPECT_EQ(2, wrapper.Get(key));
    EXPECT_EQ(std::make_optional(2), wrapper.GetOptional(key));
    /// [Sample LruCacheWrapper]
}

UTEST(LruCacheWrapper, HitWrapper) {
    auto counter = std::make_shared<Counter>();

    auto cache_ptr = CreateSimpleCachePtr();
    SimpleWrapper wrapper(cache_ptr, UpdateValue(counter, 1));

    const SimpleCacheKey key = "my-key";

    counter->Flush();
    EXPECT_EQ(std::nullopt, wrapper.GetOptional(key));
    EXPECT_EQ(Counter::Zero(), *counter);

    WriteAndReadFromDump(*cache_ptr);
    counter->Flush();
    EXPECT_EQ(1, wrapper.Get(key));
    EXPECT_EQ(Counter::One(), *counter);

    counter->Flush();
    WriteAndReadFromDump(*cache_ptr);
    EXPECT_EQ(std::make_optional(1), wrapper.GetOptional(key));
    EXPECT_EQ(Counter::Zero(), *counter);
}

USERVER_NAMESPACE_END
