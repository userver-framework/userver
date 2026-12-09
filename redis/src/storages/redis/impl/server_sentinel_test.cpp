#include <userver/utest/utest.hpp>

#include <atomic>
#include <cstdint>
#include <thread>

#include <userver/engine/sleep.hpp>
#include <userver/logging/log.hpp>
#include <userver/storages/redis/health_check_param.hpp>
#include <userver/storages/redis/reply.hpp>
#include <userver/utils/scope_guard.hpp>

#include <storages/redis/impl/keyshard_impl.hpp>
#include <storages/redis/impl/reply_status_strings.hpp>
#include <storages/redis/impl/server_common_sentinel_test.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

// 100ms should be enough, but valgrind is too slow
constexpr auto kSentinelChangeHostsWaitingTime = std::chrono::milliseconds(500);
constexpr auto kSentinelChangeHostsMaxAttempts = 10;
constexpr auto kMaxTimeoutBeforeFirstReplyAfterUpdateSecdist = std::chrono::seconds(10);

auto MakeGetRequest(
    storages::redis::impl::Sentinel& sentinel,
    const std::string& key,
    storages::redis::CommandControl cc = {}
) {
    cc.consider_ping = false;
    return sentinel.MakeRequest({"get", key}, key, false, sentinel.GetCommandControl(cc));
}

::testing::AssertionResult CheckMasterChanged(
    storages::redis::impl::Sentinel& sentinel,
    size_t expected_idx,
    int magic_value
) {
    const auto expected_value = magic_value + static_cast<std::int64_t>(expected_idx);
    for (int attempt = 1;; ++attempt) {
        const auto reply = MakeGetRequest(sentinel, "value").Get();
        LOG_DEBUG() << "got reply with type=" << reply->data.GetTypeString() << " data=" << reply->data.ToDebugString();
        if (reply->IsOk() && reply->data.IsInt() && reply->data.GetInt() == expected_value) {
            return ::testing::AssertionSuccess();
        }
        if (attempt == kSentinelChangeHostsMaxAttempts) {
            return ::testing::AssertionFailure()
                   << "Expected master " << expected_idx << " to return " << expected_value
                   << ", last GET reply had status=" << storages::redis::ToString(reply->status)
                   << " type=" << reply->data.GetTypeString() << " data=" << reply->data.ToDebugString();
        }
        engine::SleepFor(kSentinelChangeHostsWaitingTime);
    }
}

template <typename RedisTest>
void CheckStopCompletesPendingRequest(RedisTest& redis_test) {
    const logging::DefaultLoggerLevelScope log_level{logging::Level::kDebug};
    auto& master = redis_test.Master();
    const auto paused_reply = master.RegisterPausedReplyHandler("GET", storages::redis::ReplyData::CreateNil());
    const utils::ScopeGuard close_masters{[&redis_test] { redis_test.Masters().clear(); }};
    storages::redis::CommandControl command_control;
    command_control.timeout_single = kSuccessTimeout * 2;
    command_control.timeout_all = kSuccessTimeout * 2;
    command_control.max_retries = 1;
    command_control.force_request_to_master = true;

    auto request = MakeGetRequest(redis_test.SentinelClient(), "pending-on-stop", command_control);
    ASSERT_TRUE(paused_reply->WaitForRequest(kSuccessTimeout));

    redis_test.ResetSentinelClient();

    const auto reply = request.Get();
    EXPECT_EQ(reply->status, storages::redis::ReplyStatus::kEndOfFileError);
}

}  // namespace

UTEST(Redis, ClusterStopCompletesPendingRequest) {
    ClusterTest cluster_test(1);
    CheckStopCompletesPendingRequest(cluster_test);
}

UTEST(Redis, SentinelStopCompletesPendingRequest) {
    SentinelTest sentinel_test(1, 1, 0);
    CheckStopCompletesPendingRequest(sentinel_test);
}

UTEST(Redis, SentinelSingleMaster) {
    const size_t master_count = 1;
    const size_t slave_count = 0;
    const size_t sentinel_count = 1;
    const int magic_value = 2;

    SentinelTest sentinel_test(sentinel_count, master_count, slave_count, magic_value);
    auto& sentinel = sentinel_test.SentinelClient();

    EXPECT_TRUE(sentinel_test.Master().WaitForFirstPingReply(kSuccessTimeout));

    auto res = MakeGetRequest(sentinel, "value").Get();
    ASSERT_TRUE(res->data.IsInt());
    EXPECT_TRUE(res->data.GetInt() == magic_value);
}

UTEST(Redis, SentinelRetriesKeepOverallTimeout) {
    const size_t master_count = 1;
    const size_t slave_count = 0;
    const size_t sentinel_count = 1;
    const auto reply_delay = kSuccessTimeout / 20;
    std::atomic<size_t> attempts{0};

    SentinelTest sentinel_test(sentinel_count, master_count, slave_count);
    auto& sentinel = sentinel_test.SentinelClient();
    auto& master = sentinel_test.Master();
    master.RegisterHandlerFunc("GET", {}, [&](auto connection, const auto&) {
        if (++attempts < 3) {
            engine::SleepFor(reply_delay);
            master.SendReplyError(std::move(connection), "TRYAGAIN temporary failure");
        } else {
            master.SendReplyOk(std::move(connection), "OK");
        }
    });

    storages::redis::CommandControl control;
    control.timeout_single = reply_delay * 3;
    control.timeout_all = reply_delay * 3;
    control.max_retries = 3;
    control.force_request_to_master = true;

    const auto reply = MakeGetRequest(sentinel, "retry-timeout", control).Get();
    ASSERT_TRUE(reply->IsOk());
    EXPECT_EQ(attempts.load(), 3);
}

UTEST(Redis, SentinelConfiguredDisconnectGrace) {
    const size_t master_count = 1;
    const size_t slave_count = 0;
    const size_t sentinel_count = 1;

    SentinelTest default_test(sentinel_count, master_count, slave_count);
    SentinelTest sentinel_test(sentinel_count, master_count, slave_count, std::chrono::seconds::zero());
    auto& sentinel = sentinel_test.SentinelClient();
    const storages::redis::HealthCheckParams health{storages::redis::WaitConnectedMode::kMaster};
    ASSERT_TRUE(sentinel.IsReady(health));

    default_test.Masters().clear();
    sentinel_test.Masters().clear();
    const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
    while (sentinel.IsReady(health) && !deadline.IsReached()) {
        engine::SleepFor(std::chrono::milliseconds(10));
    }

    EXPECT_FALSE(sentinel.IsReady(health));
    EXPECT_TRUE(default_test.SentinelClient().IsReady(health));
}

UTEST(Redis, SentinelMastersChanging) {
    const size_t master_count = 3;
    const size_t slave_count = 0;
    const size_t sentinel_count = 1;
    const int magic_value_add = 98;
    size_t master_idx{0};

    SentinelTest sentinel_test(sentinel_count, master_count, slave_count, magic_value_add);
    auto& sentinel = sentinel_test.SentinelClient();

    for (size_t i = 0; i < master_count; i++) {
        if (master_idx != i) {
            master_idx = i;
            auto masters_handler = sentinel_test.Sentinel().RegisterSentinelMastersHandler(
                {{sentinel_test.RedisName(), kLocalhost, sentinel_test.Master(master_idx).GetPort()}}
            );
            sentinel.ForceUpdateHosts();
            EXPECT_TRUE(masters_handler->WaitForFirstReply(kSuccessTimeout));
            EXPECT_TRUE(sentinel_test.Master(master_idx).WaitForFirstPingReply(kSentinelChangeHostsWaitingTime));
        }

        ASSERT_TRUE(CheckMasterChanged(sentinel, master_idx, magic_value_add));
    }
}

UTEST(Redis, SentinelReadonlyRefreshesMaster) {
    const size_t master_count = 2;
    const size_t slave_count = 0;
    const size_t sentinel_count = 1;
    const int magic_value_add = 0;

    for (const bool enabled : {false, true}) {
        SCOPED_TRACE(enabled);
        SentinelTest sentinel_test(sentinel_count, master_count, slave_count, std::chrono::seconds::zero(), enabled);
        auto& sentinel = sentinel_test.SentinelClient();

        auto old_masters_handler = sentinel_test.Sentinel().RegisterSentinelMastersHandler(
            {{sentinel_test.RedisName(), kLocalhost, sentinel_test.Master().GetPort()}}
        );
        const auto deadline = engine::Deadline::FromDuration(kSuccessTimeout);
        while (old_masters_handler->GetReplyCount() < 2 && !deadline.IsReached()) {
            engine::SleepFor(std::chrono::milliseconds(10));
        }

        ASSERT_GE(old_masters_handler->GetReplyCount(), 2);
        engine::SleepFor(std::chrono::milliseconds(50));

        auto new_masters_handler = sentinel_test.Sentinel().RegisterSentinelMastersHandler(
            {{sentinel_test.RedisName(), kLocalhost, sentinel_test.Master(1).GetPort()}}
        );
        auto readonly_handler = sentinel_test.Master().RegisterErrorReplyHandler("GET", "READONLY replica");
        storages::redis::CommandControl cc;
        cc.force_request_to_master = true;
        cc.max_retries = 1;
        auto request = MakeGetRequest(sentinel, "value", cc);

        ASSERT_TRUE(readonly_handler->WaitForFirstReply(kSuccessTimeout));
        EXPECT_TRUE(request.Get()->IsReadonlyError());
        if (enabled) {
            ASSERT_TRUE(new_masters_handler->WaitForFirstReply(std::chrono::milliseconds(1500)));
            ASSERT_TRUE(sentinel_test.Master(1).WaitForFirstPingReply(kSuccessTimeout));
            ASSERT_TRUE(CheckMasterChanged(sentinel, 1, magic_value_add));
        } else {
            EXPECT_FALSE(new_masters_handler->WaitForFirstReply(kSentinelChangeHostsWaitingTime));
        }
    }
}

UTEST(Redis, SentinelUnavailableMasterRefreshesTopology) {
    const size_t master_count = 2;
    const size_t slave_count = 0;
    const size_t sentinel_count = 1;
    const int magic_value_add = 0;
    const bool enabled = true;
    SentinelTest sentinel_test(sentinel_count, master_count, slave_count, std::chrono::seconds::zero(), enabled);
    auto& sentinel = sentinel_test.SentinelClient();

    const auto old_master_port = sentinel_test.Master().GetPort();
    sentinel_test.Masters().at(0).reset();
    const storages::redis::HealthCheckParams health{storages::redis::WaitConnectedMode::kMaster};
    const auto disconnect_deadline = engine::Deadline::FromDuration(kSuccessTimeout);
    while (sentinel.IsReady(health) && !disconnect_deadline.IsReached()) {
        engine::SleepFor(std::chrono::milliseconds(10));
    }

    ASSERT_FALSE(sentinel.IsReady(health));
    auto old_masters_handler =
        sentinel_test.Sentinel()
            .RegisterSentinelMastersHandler({{sentinel_test.RedisName(), kLocalhost, old_master_port}});
    const auto deadline = engine::Deadline::FromDuration(kSuccessTimeout);
    while (old_masters_handler->GetReplyCount() < 2 && !deadline.IsReached()) {
        engine::SleepFor(std::chrono::milliseconds(10));
    }

    ASSERT_GE(old_masters_handler->GetReplyCount(), 2);
    engine::SleepFor(std::chrono::milliseconds(50));
    const auto old_reply_count = old_masters_handler->GetReplyCount();
    storages::redis::CommandControl cc;
    cc.force_request_to_master = true;
    cc.max_retries = 1;
    cc.timeout_all = std::chrono::milliseconds(100);
    cc.timeout_single = std::chrono::milliseconds(100);
    auto first_request = MakeGetRequest(sentinel, "value", cc);
    static_cast<void>(first_request.Get());

    const auto refresh_deadline = engine::Deadline::FromDuration(std::chrono::milliseconds(1500));
    while (old_masters_handler->GetReplyCount() == old_reply_count && !refresh_deadline.IsReached()) {
        engine::SleepFor(std::chrono::milliseconds(10));
    }

    ASSERT_GT(old_masters_handler->GetReplyCount(), old_reply_count);
    engine::SleepFor(std::chrono::milliseconds(300));
    const auto new_master_port = sentinel_test.Master(1).GetPort();
    auto new_masters_handler =
        sentinel_test.Sentinel()
            .RegisterSentinelMastersHandler({{sentinel_test.RedisName(), kLocalhost, new_master_port}});
    auto second_request = MakeGetRequest(sentinel, "value", cc);
    static_cast<void>(second_request.Get());

    ASSERT_TRUE(new_masters_handler->WaitForFirstReply(std::chrono::milliseconds(1500)));
    ASSERT_TRUE(sentinel_test.Master(1).WaitForFirstPingReply(kSuccessTimeout));
    ASSERT_TRUE(CheckMasterChanged(sentinel, 1, magic_value_add));
}

UTEST(Redis, SentinelMastersChangingErrors) {
    const size_t master_count = 5;
    const size_t slave_count = 0;
    const size_t sentinel_count = 3;
    const size_t bad_redis_idx = 3;
    const int magic_value_add = 132;
    const size_t redis_thread_count = 3;
    size_t master_idx{0};

    SentinelTest sentinel_test(sentinel_count, master_count, slave_count, magic_value_add, 0, redis_thread_count);
    auto& sentinel = sentinel_test.SentinelClient();

    size_t expected_redis_idx_reply_from = master_idx;
    for (size_t i = 0; i < master_count; i++) {
        if (master_idx != i) {
            master_idx = i;
            std::vector<MockRedisServer::HandlerPtr> masters_handlers;
            for (size_t sentinel_idx = 0; sentinel_idx < sentinel_count; sentinel_idx++) {
                const size_t quorum = sentinel_count / 2 + 1;
                if (master_idx == bad_redis_idx && sentinel_idx < quorum) {
                    masters_handlers.push_back(
                        sentinel_test.Sentinel(sentinel_idx)
                            .RegisterErrorReplyHandler("SENTINEL", {"MASTERS"}, "some incorrect SENTINEL MASTERS reply")
                    );
                } else {
                    masters_handlers.push_back(
                        sentinel_test.Sentinel(sentinel_idx)
                            .RegisterSentinelMastersHandler(
                                {{sentinel_test.RedisName(), kLocalhost, sentinel_test.Master(master_idx).GetPort()}}
                            )
                    );
                }
            }
            sentinel.ForceUpdateHosts();
            for (auto& handler : masters_handlers) {
                EXPECT_TRUE(handler->WaitForFirstReply(kSuccessTimeout));
            }
            if (master_idx == bad_redis_idx) {
                EXPECT_FALSE(sentinel_test.Master(master_idx).WaitForFirstPingReply(kSentinelChangeHostsWaitingTime));
            } else {
                EXPECT_TRUE(sentinel_test.Master(master_idx).WaitForFirstPingReply(kSentinelChangeHostsWaitingTime));
                expected_redis_idx_reply_from = master_idx;
            }
        }

        ASSERT_TRUE(CheckMasterChanged(sentinel, expected_redis_idx_reply_from, magic_value_add));
    }
}

UTEST(Redis, SentinelMasterAndSlave) {
    const size_t master_count = 1;
    const size_t slave_count = 1;
    const size_t sentinel_count = 1;
    const int magic_value_master = 238;
    const int magic_value_slave = -238;

    SentinelTest sentinel_test(sentinel_count, master_count, slave_count, magic_value_master, magic_value_slave);
    auto& sentinel = sentinel_test.SentinelClient();

    EXPECT_TRUE(sentinel_test.Master().WaitForFirstPingReply(kSuccessTimeout));
    EXPECT_TRUE(sentinel_test.Slave().WaitForFirstPingReply(kSuccessTimeout));

    {
        auto res = MakeGetRequest(sentinel, "value").Get();
        ASSERT_TRUE(res->data.IsInt());
        EXPECT_TRUE(res->data.GetInt() == magic_value_slave);
    }

    {
        storages::redis::CommandControl force_master_cc;
        force_master_cc.force_request_to_master = true;
        auto res = MakeGetRequest(sentinel, "value", force_master_cc).Get();
        ASSERT_TRUE(res->data.IsInt());
        EXPECT_TRUE(res->data.GetInt() == magic_value_master);
    }
}

UTEST(Redis, SentinelCcRetryToMasterOnNilReply) {
    const size_t master_count = 1;
    const size_t slave_count = 1;
    const size_t sentinel_count = 1;
    const int magic_value_master = 238;

    SentinelTest sentinel_test(sentinel_count, master_count, slave_count, magic_value_master);
    auto& sentinel = sentinel_test.SentinelClient();

    EXPECT_TRUE(sentinel_test.Master().WaitForFirstPingReply(kSuccessTimeout));
    EXPECT_TRUE(sentinel_test.Slave().WaitForFirstPingReply(kSuccessTimeout));

    sentinel_test.Slave().RegisterNilReplyHandler("GET");

    {
        auto res = MakeGetRequest(sentinel, "slave_nil").Get();
        EXPECT_TRUE(res->data.IsNil());
    }
    {
        storages::redis::CommandControl force_master_cc;
        force_master_cc.max_retries = 1;
        force_master_cc.force_request_to_master = true;
        auto res = MakeGetRequest(sentinel, "slave_nil", force_master_cc).Get();
        EXPECT_TRUE(res->data.IsInt());
        EXPECT_TRUE(res->data.GetInt() == magic_value_master);
    }
    {
        storages::redis::CommandControl no_force_master_cc;
        no_force_master_cc.max_retries = 2;
        no_force_master_cc.force_request_to_master = false;
        auto res = MakeGetRequest(sentinel, "slave_nil", no_force_master_cc).Get();
        EXPECT_TRUE(res->data.IsNil());
    }
    {
        storages::redis::CommandControl cc;
        cc.max_retries = 1;
        cc.force_retries_to_master_on_nil_reply = true;
        auto res = MakeGetRequest(sentinel, "slave_nil", cc).Get();
        EXPECT_TRUE(res->data.IsNil());
    }
    {
        storages::redis::CommandControl cc;
        cc.max_retries = 2;
        cc.force_retries_to_master_on_nil_reply = true;
        auto res = MakeGetRequest(sentinel, "slave_nil", cc).Get();
        EXPECT_TRUE(res->data.IsInt());
        EXPECT_TRUE(res->data.GetInt() == magic_value_master);
    }
    {
        storages::redis::CommandControl cc;
        cc.max_retries = 2;
        auto res = MakeGetRequest(sentinel, "slave_nil", cc).Get();
        EXPECT_TRUE(res->data.IsNil());
    }

    auto slave_nil_handler = sentinel_test.Slave().RegisterNilReplyHandler("GET", {"master_nil"});
    auto master_nil_handler = sentinel_test.Master().RegisterNilReplyHandler("GET", {"master_nil"});
    {
        storages::redis::CommandControl cc;
        cc.max_retries = 5;
        cc.force_retries_to_master_on_nil_reply = true;
        auto res = MakeGetRequest(sentinel, "master_nil", cc).Get();
        EXPECT_TRUE(res->data.IsNil());
        EXPECT_EQ(slave_nil_handler->GetReplyCount(), 1UL);
        EXPECT_EQ(master_nil_handler->GetReplyCount(), 1UL);
    }
}

UTEST(Redis, SentinelClusterdown) {
    const size_t master_count = 3;
    ClusterTest sentinel_test{master_count};
    auto& sentinel = sentinel_test.SentinelClient();

    EXPECT_TRUE(sentinel_test.Master().WaitForFirstPingReply(kSuccessTimeout));
    EXPECT_TRUE(sentinel_test.Slave().WaitForFirstPingReply(kSuccessTimeout));

    for (auto& server : sentinel_test.Slaves()) {
        server->RegisterErrorReplyHandler("GET", "CLUSTERDOWN");
    }

    for (auto& server : sentinel_test.Masters()) {
        server->RegisterErrorReplyHandler("GET", "CLUSTERDOWN");
    }

    storages::redis::CommandControl cc;
    cc.max_retries = 2;
    std::string key = "some key";
    auto res = sentinel.MakeRequest({"GET", key}, key, false, sentinel.GetCommandControl(cc)).Get();
    EXPECT_TRUE(!res->IsOk());
    EXPECT_TRUE(res->status != storages::redis::ReplyStatus::kOk);
    EXPECT_TRUE(res->data.IsError());
}

UTEST(Redis, SentinelForceShardIdx) {
    const size_t shard_count = 3;
    const size_t sentinel_count = 1;
    const int magic_value_add = 98;

    SentinelShardTest sentinel_test(sentinel_count, shard_count, magic_value_add, magic_value_add);
    auto& sentinel = sentinel_test.SentinelClient();

    for (size_t shard_idx = 0; shard_idx < shard_count; shard_idx++) {
        EXPECT_TRUE(sentinel_test.Master(shard_idx).WaitForFirstPingReply(kSentinelChangeHostsWaitingTime)
        ) << "shard_idx="
          << shard_idx;
        storages::redis::CommandControl cc;
        cc.force_shard_idx = shard_idx;
        auto res = MakeGetRequest(sentinel, "value", cc).Get();
        LOG_DEBUG() << "got reply with type=" << res->data.GetTypeString() << " data=" << res->data.ToDebugString();
        ASSERT_TRUE(res->data.IsInt());
        EXPECT_EQ(shard_idx, static_cast<size_t>(res->data.GetInt() - magic_value_add)) << " shard_idx=" << shard_idx;
    }
}

UTEST(Redis, SentinelUpdateSettings) {
    // Verify that UpdateSettings switches the sentinel to a new sentinel server.
    const size_t master_count = 1;
    const size_t slave_count = 0;
    const size_t sentinel_count = 1;
    const int magic_value = 42;

    SentinelTest sentinel_test(sentinel_count, master_count, slave_count, magic_value);
    auto& sentinel = sentinel_test.SentinelClient();

    EXPECT_TRUE(sentinel_test.Sentinel().WaitForFirstPingReply(kSuccessTimeout));
    EXPECT_TRUE(sentinel_test.Master().WaitForFirstPingReply(kSuccessTimeout));

    // Create a new sentinel server that will replace the old one.
    auto new_sentinel = std::make_unique<MockRedisServer>("new-sentinel");
    new_sentinel->RegisterPingHandler();
    auto masters_handler =
        new_sentinel
            ->RegisterSentinelMastersHandler({{sentinel_test.RedisName(), kLocalhost, sentinel_test.Master().GetPort()}}
            );
    new_sentinel->RegisterSentinelSlavesHandler(sentinel_test.RedisName(), {});

    // Build new settings pointing to the new sentinel server.
    secdist::RedisSettings new_settings;
    new_settings.shards = {sentinel_test.RedisName()};
    new_settings.sentinels.emplace_back(kLocalhost, new_sentinel->GetPort());

    sentinel.UpdateSettings(new_settings);

    EXPECT_TRUE(masters_handler->WaitForFirstReply(kMaxTimeoutBeforeFirstReplyAfterUpdateSecdist));
}

USERVER_NAMESPACE_END
