#include <userver/utest/utest.hpp>

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include <storages/mongo/cdriver/request_helpers.hpp>
#include <storages/mongo/congestion_control/limiter.hpp>
#include <storages/mongo/util_mongotest.hpp>
#include <userver/clients/dns/resolver.hpp>
#include <userver/engine/deadline.hpp>
#include <userver/engine/single_consumer_event.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/engine/task/task.hpp>
#include <userver/formats/bson/inline.hpp>
#include <userver/fs/blocking/temp_file.hpp>
#include <userver/fs/blocking/write.hpp>
#include <userver/storages/mongo/collection.hpp>
#include <userver/storages/mongo/exception.hpp>
#include <userver/storages/mongo/multi_mongo.hpp>
#include <userver/storages/mongo/pool.hpp>
#include <userver/storages/mongo/pool_config.hpp>
#include <userver/storages/secdist/provider_component.hpp>
#include <userver/storages/secdist/secdist.hpp>
#include <userver/utils/mock_now.hpp>
#include <userver/utils/resource_scopes.hpp>
#include <userver/utils/string_literal.hpp>

#include <dynamic_config/variables/MONGO_CONNECTION_POOL_SETTINGS.hpp>
#include <dynamic_config/variables/MONGO_DEFAULT_MAX_TIME_MS.hpp>

USERVER_NAMESPACE_BEGIN

namespace mongo = storages::mongo;

UTEST(MultiMongo, DynamicSecdistUpdate) {
    constexpr std::string_view kSecdistInitJson = R"~(
  {
      "mongo_settings": {
      }
  }
  )~";

    constexpr std::string_view kSecdistUpdateJsonFormat = R"~(
  {{
      "mongo_settings": {{
          "admin": {{
              "uri": "{}"
          }}
      }}
  }}
  )~";

    struct SecdistConfigStorage {
        SecdistConfigStorage(utils::ResourceScopeStorage& scopes, storages::secdist::Secdist& secdist) {
            secdist.UpdateAndListen(
                scopes,
                this,
                "test/multimongo_update_secdist",
                &SecdistConfigStorage::OnSecdistUpdate
            );
        }

        void OnSecdistUpdate(const storages::secdist::SecdistConfig& secdist_config_update) {
            if (updates_counter == 1) {
                // prevents test flaps
                EXPECT_TRUE(file_updated.WaitForEventFor(utest::kMaxTestWaitTime));
            }

            if (updates_counter < 2) {
                secdist_config = secdist_config_update;
            }
            updates_counter++;
            if (updates_counter == 2) {
                updated_twice.Send();
            }
        };

        storages::secdist::SecdistConfig secdist_config;
        std::atomic<int> updates_counter{0};
        engine::SingleConsumerEvent file_updated{engine::SingleConsumerEvent::NoAutoReset{}};
        engine::SingleConsumerEvent updated_twice{engine::SingleConsumerEvent::NoAutoReset{}};
    };

    auto dns_resolver = MakeDnsResolver();

    auto temp_file = fs::blocking::TempFile::Create();
    fs::blocking::RewriteFileContents(temp_file.GetPath(), kSecdistInitJson);

    storages::secdist::DefaultLoader provider{
        {temp_file.GetPath(),
         storages::secdist::SecdistFormat::kJson,
         false,
         std::nullopt,
         &engine::current_task::GetTaskProcessor(),
         {}}
    };
    storages::secdist::Secdist secdist{{&provider, std::chrono::milliseconds(100)}};
    utils::WithResourceScopes<SecdistConfigStorage> scoped_storage(std::in_place, secdist);
    auto& storage = *scoped_storage;
    EXPECT_EQ(storage.updates_counter.load(), 1);

    const auto dynamic_config = MakeDynamicConfig();
    utils::WithResourceScopes<mongo::MultiMongo> multi_mongo(
        std::in_place,
        "userver_multimongo_test",
        secdist,
        MakeTestPoolConfig(),
        &dns_resolver,
        dynamic_config.GetSource()
    );

    UEXPECT_THROW(multi_mongo->AddPool("admin"), storages::mongo::InvalidConfigException);
    UEXPECT_THROW(multi_mongo->GetPool("admin"), storages::mongo::PoolNotFoundException);

    fs::blocking::RewriteFileContents(
        temp_file.GetPath(),
        fmt::format(kSecdistUpdateJsonFormat, GetTestsuiteMongoUri("admin"))
    );
    ASSERT_EQ(storage.updates_counter.load(), 1);
    storage.file_updated.Send();
    EXPECT_TRUE(storage.updated_twice.WaitForEventFor(utest::kMaxTestWaitTime));

    UEXPECT_NO_THROW(multi_mongo->AddPool("admin"));
    auto admin_pool = multi_mongo->GetPool("admin");

    static constexpr utils::StringLiteral kSysVerCollName = "system.version";

    EXPECT_TRUE(admin_pool->HasCollection(kSysVerCollName));
    UEXPECT_NO_THROW(admin_pool->GetCollection(std::string{kSysVerCollName}));
}

namespace {
class MultiMongoPool : public MongoPoolFixture {};
}  // namespace

UTEST_F(MultiMongoPool, DynamicSecdistUpdateAfterPoolCreation) {
    constexpr std::string_view k_secdist_json_format = R"({{"mongo_settings":{{"test":{{"uri":"{}"}}}}}})";
    constexpr auto k_update_period = std::chrono::milliseconds{100};
    constexpr auto k_poll_interval = std::chrono::milliseconds{10};
    const std::string k_other_database = kTestDatabaseNamePrefix + "multimongo_secdist_reload";
    const std::string k_collection = "secdist_reload";
    auto& old_pool = GetDefaultPool();
    auto new_pool = MakePool(k_other_database, {});
    old_pool.GetCollection(k_collection).InsertOne(formats::bson::MakeDoc("_id", 1));
    new_pool.GetCollection(k_collection).InsertOne(formats::bson::MakeDoc("_id", 2));

    auto dns_resolver = MakeDnsResolver();
    const auto dynamic_config = MakeDynamicConfig();
    auto temp_file = fs::blocking::TempFile::Create();
    fs::blocking::RewriteFileContents(
        temp_file.GetPath(),
        fmt::format(k_secdist_json_format, GetTestsuiteMongoUri(kTestDatabaseDefaultName))
    );
    storages::secdist::DefaultLoader provider{
        {temp_file.GetPath(),
         storages::secdist::SecdistFormat::kJson,
         false,
         std::nullopt,
         &engine::current_task::GetTaskProcessor(),
         {}}
    };
    storages::secdist::Secdist secdist{{&provider, k_update_period}};
    utils::WithResourceScopes<mongo::MultiMongo> multi_mongo(
        std::in_place,
        "userver_multimongo_reload_test",
        secdist,
        MakeTestPoolConfig(),
        &dns_resolver,
        dynamic_config.GetSource()
    );
    multi_mongo->AddPool("test");
    const auto pool = multi_mongo->GetPool("test");
    auto collection = pool->GetCollection(k_collection);
    ASSERT_EQ(1, collection.Count(formats::bson::MakeDoc("_id", 1)));
    ASSERT_EQ(0, collection.Count(formats::bson::MakeDoc("_id", 2)));

    fs::blocking::RewriteFileContents(
        temp_file.GetPath(),
        fmt::format(k_secdist_json_format, GetTestsuiteMongoUri(k_other_database))
    );
    const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
    while (collection.Count(formats::bson::MakeDoc("_id", 2)) == 0 && !deadline.IsReached()) {
        engine::SleepFor(k_poll_interval);
    }
    ASSERT_EQ(1, collection.Count(formats::bson::MakeDoc("_id", 2)));
    EXPECT_EQ(0, collection.Count(formats::bson::MakeDoc("_id", 1)));
    EXPECT_EQ(pool, multi_mongo->GetPool("test"));
    EXPECT_EQ(1, pool->GetCollection(k_collection).Count(formats::bson::MakeDoc("_id", 2)));

    collection.InsertOne(formats::bson::MakeDoc("_id", 3));
    EXPECT_EQ(1, new_pool.GetCollection(k_collection).Count(formats::bson::MakeDoc("_id", 3)));
    EXPECT_EQ(0, old_pool.GetCollection(k_collection).Count(formats::bson::MakeDoc("_id", 3)));
}

namespace {

using namespace std::chrono_literals;

class MultiMongoLifetime : public ::testing::Test {
protected:
    MultiMongoLifetime()
        : provider_(
              {file_.GetPath(),
               storages::secdist::SecdistFormat::kJson,
               false,
               std::nullopt,
               &engine::current_task::GetTaskProcessor(),
               {}}
          ),
          secdist_({&provider_, 0ms})
    {
        utils::datetime::MockNowSet(std::chrono::system_clock::now());
    }

    auto MakeMultiMongo(std::optional<std::chrono::seconds> lifetime = std::nullopt) {
        auto config = MakeTestPoolConfig();
        config.maintenance_period = 1h;
        config.pool_settings.max_connection_lifetime = lifetime;
        return utils::WithResourceScopes<mongo::MultiMongo>(
            std::in_place,
            "multi_lifetime",
            secdist_,
            config,
            &resolver_,
            dynamic_config_.GetSource()
        );
    }

    struct Settings {
        int lifetime;
        int max_size = 16;
    };

    void SetLifetime(Settings config) {
        const auto settings = formats::json::FromString(fmt::format(
            R"({{
                "__default__": {{"max_size": 16, "idle_limit": 4, "initial_size": 1,
                                "connecting_limit": 8, "max_connection_lifetime": 120}},
                "multi_lifetime": {{"max_size": {}, "idle_limit": 4, "initial_size": 1,
                                    "connecting_limit": 8, "max_connection_lifetime": {}}}
            }})",
            config.max_size,
            config.lifetime
        ));
        dynamic_config_.Extend({{::dynamic_config::MONGO_CONNECTION_POOL_SETTINGS, settings}});
    }

    void SetMaxTime(std::chrono::milliseconds value) {
        dynamic_config_.Extend({{::dynamic_config::MONGO_DEFAULT_MAX_TIME_MS, value}});
    }

    void ClearDynamicSettings() {
        dynamic_config_.Extend({{::dynamic_config::MONGO_CONNECTION_POOL_SETTINGS, formats::json::FromString("{}")}});
    }

private:
    static fs::blocking::TempFile MakeSecdistFile() {
        auto file = fs::blocking::TempFile::Create();
        fs::blocking::RewriteFileContents(
            file.GetPath(),
            fmt::format(
                R"({{"mongo_settings": {{"test": {{"uri": "{0}"}}, "other": {{"uri": "{0}"}}}}}})",
                GetTestsuiteMongoUri(kTestDatabaseDefaultName)
            )
        );
        return file;
    }

    clients::dns::Resolver resolver_ = MakeDnsResolver();
    dynamic_config::StorageMock dynamic_config_ = MakeDynamicConfig();
    fs::blocking::TempFile file_ = MakeSecdistFile();
    storages::secdist::DefaultLoader provider_;
    storages::secdist::Secdist secdist_;
};

}  // namespace

UTEST_F(MultiMongoLifetime, ComponentSettingsApplyOnCreationAndUpdate) {
    SetLifetime({.lifetime = 30});
    auto multi_mongo = MakeMultiMongo();
    multi_mongo->AddPool("test");
    const auto pool = multi_mongo->GetPool("test");
    auto& impl = mongo::impl::cdriver::GetCDriverPool(GetPoolImpl(*pool));
    const auto& closed = impl.GetStatistics().pool->closed;

    utils::datetime::MockSleep(31s);
    impl.Acquire().reset();
    EXPECT_EQ(1, closed.Load().value);

    SetLifetime({.lifetime = 120});
    utils::datetime::MockSleep(31s);
    impl.Acquire().reset();
    EXPECT_EQ(1, closed.Load().value);

    SetLifetime({.lifetime = 30});
    impl.Acquire().reset();
    EXPECT_EQ(2, closed.Load().value);
}

UTEST_F(MultiMongoLifetime, ActivationAppliesSettingsUpdatedAfterAddPool) {
    SetLifetime({.lifetime = 120});
    auto multi_mongo = MakeMultiMongo();
    auto set = multi_mongo->NewPoolSet();
    set.AddPool("test");

    SetLifetime({.lifetime = 30, .max_size = 8});
    set.Activate();
    const auto pool = multi_mongo->GetPool("test");
    auto& impl = mongo::impl::cdriver::GetCDriverPool(GetPoolImpl(*pool));
    EXPECT_EQ(8, impl.MaxSize());
    utils::datetime::MockSleep(31s);
    impl.Acquire().reset();
    EXPECT_EQ(1, impl.GetStatistics().pool->closed.Load().value);
}

UTEST_F(MultiMongoLifetime, ChangingOtherPoolsKeepsCongestionControlLimit) {
    auto multi_mongo = MakeMultiMongo();
    multi_mongo->AddPool("test");
    const auto pool = multi_mongo->GetPool("test");
    auto& impl = mongo::impl::cdriver::GetCDriverPool(GetPoolImpl(*pool));
    mongo::cc::Limiter limiter(impl);
    limiter.SetLimit({1});

    multi_mongo->AddPool("other");
    EXPECT_EQ(1, impl.MaxSize());

    limiter.SetLimit({1});
    EXPECT_TRUE(multi_mongo->RemovePool("other"));
    EXPECT_EQ(1, impl.MaxSize());
}

UTEST_F(MultiMongoLifetime, RemovedPoolIsReleasedWithoutFurtherUpdates) {
    auto multi_mongo = MakeMultiMongo();
    multi_mongo->AddPool("test");
    const std::weak_ptr<mongo::Pool> removed_pool = multi_mongo->GetPool("test");

    ASSERT_TRUE(multi_mongo->RemovePool("test"));

    const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
    while (!removed_pool.expired() && !deadline.IsReached()) {
        engine::SleepFor(10ms);
    }
    EXPECT_TRUE(removed_pool.expired());
}

UTEST_F(MultiMongoLifetime, ReplacingPoolWithSameAliasAppliesLatestSettings) {
    auto multi_mongo = MakeMultiMongo();
    auto prepared = multi_mongo->NewPoolSet();
    prepared.AddPool("test");
    multi_mongo->AddPool("test");
    const auto old_pool = multi_mongo->GetPool("test");

    SetLifetime({.lifetime = 30, .max_size = 8});
    prepared.Activate();
    const auto pool = multi_mongo->GetPool("test");
    EXPECT_NE(old_pool, pool);
    auto& impl = mongo::impl::cdriver::GetCDriverPool(GetPoolImpl(*pool));
    EXPECT_EQ(8, impl.MaxSize());
    utils::datetime::MockSleep(31s);
    impl.Acquire().reset();
    EXPECT_EQ(1, impl.GetStatistics().pool->closed.Load().value);
}

UTEST_F(MultiMongoLifetime, UnrelatedConfigUpdateKeepsCongestionControlLimit) {
    auto multi_mongo = MakeMultiMongo();
    multi_mongo->AddPool("test");
    const auto pool = multi_mongo->GetPool("test");
    auto& impl = mongo::impl::cdriver::GetCDriverPool(GetPoolImpl(*pool));
    mongo::cc::Limiter limiter(impl);
    limiter.SetLimit({1});
    SetMaxTime(800ms);
    EXPECT_EQ(1, impl.MaxSize());

    SetLifetime({.lifetime = 30});
    ClearDynamicSettings();
    EXPECT_EQ(16, impl.MaxSize());
    limiter.SetLimit({1});
    SetMaxTime(900ms);
    EXPECT_EQ(1, impl.MaxSize());
}

UTEST_F(MultiMongoLifetime, RemovingDynamicSettingsRestoresStaticSettings) {
    SetLifetime({.lifetime = 30, .max_size = 8});
    auto multi_mongo = MakeMultiMongo(120s);
    multi_mongo->AddPool("test");
    const auto pool = multi_mongo->GetPool("test");
    auto& impl = mongo::impl::cdriver::GetCDriverPool(GetPoolImpl(*pool));
    EXPECT_EQ(8, impl.MaxSize());

    ClearDynamicSettings();
    EXPECT_EQ(16, impl.MaxSize());
    utils::datetime::MockSleep(31s);
    impl.Acquire().reset();
    EXPECT_EQ(0, impl.GetStatistics().pool->closed.Load().value);

    multi_mongo->RemovePool("test");
    multi_mongo->AddPool("test");
    const auto new_pool = multi_mongo->GetPool("test");
    auto& new_impl = mongo::impl::cdriver::GetCDriverPool(GetPoolImpl(*new_pool));
    utils::datetime::MockSleep(31s);
    new_impl.Acquire().reset();
    EXPECT_EQ(0, new_impl.GetStatistics().pool->closed.Load().value);

    utils::datetime::MockSleep(121s);
    new_impl.Acquire().reset();
    EXPECT_EQ(1, new_impl.GetStatistics().pool->closed.Load().value);
}

USERVER_NAMESPACE_END
