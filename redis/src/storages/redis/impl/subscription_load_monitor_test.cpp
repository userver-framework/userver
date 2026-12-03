#include "subscription_load_monitor.hpp"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <semaphore>
#include <type_traits>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include <userver/dynamic_config/test_helpers.hpp>
#include <userver/engine/deadline.hpp>
#include <userver/engine/single_consumer_event.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/storages/redis/reply.hpp>
#include <userver/utest/utest.hpp>
#include <userver/utils/fast_scope_guard.hpp>
#include <userver/utils/function_ref.hpp>
#include <userver/utils/retry_budget.hpp>

#include <storages/redis/impl/cluster_shard.hpp>
#include <storages/redis/impl/command.hpp>
#include <storages/redis/impl/connection_kind.hpp>
#include <storages/redis/impl/mock_server_test.hpp>
#include <storages/redis/impl/redis.hpp>
#include <storages/redis/impl/redis_connection_holder.hpp>
#include <storages/redis/impl/redis_stats.hpp>
#include <storages/redis/impl/sentinel.hpp>
#include <storages/redis/impl/thread_pools.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::redis::impl {
namespace {

using namespace std::chrono_literals;

static_assert(!std::is_copy_constructible_v<SubscriptionLoadMonitor>);
static_assert(!std::is_move_constructible_v<SubscriptionLoadMonitor>);
static_assert(!std::is_copy_assignable_v<SubscriptionLoadMonitor>);
static_assert(!std::is_move_assignable_v<SubscriptionLoadMonitor>);

class ControlledInfoServer final : public MockRedisServer {
public:
    using InfoHandler = std::function<void(ControlledInfoServer&, ConnectionPtr)>;

    explicit ControlledInfoServer(InfoHandler handler)
        : MockRedisServer("controlled_load_monitor"),
          info_handler_(std::move(handler))
    {
        RegisterPingHandler();
    }

    ~ControlledInfoServer() override { Stop(); }

protected:
    void OnCommand(ConnectionPtr connection, const Reply& command) override {
        if (command.data.GetArray().front().GetString() == "INFO") {
            info_handler_(*this, std::move(connection));
        } else if (command.data.GetArray().front().GetString() == "QUIT") {
            connection->socket.Close();
        } else {
            MockRedisServer::OnCommand(std::move(connection), command);
        }
    }

private:
    const InfoHandler info_handler_;
};

SubscriptionBalancingSettings MonitorSettings() {
    SubscriptionBalancingSettings settings;
    settings.strategy = SubscriptionBalancingStrategy::kByNetLoad;
    settings.load_poll_interval = 20ms;
    settings.load_max_age = 1s;
    return settings;
}

std::shared_ptr<const RedisConnectionHolder> ConnectInstance(
    const std::shared_ptr<ThreadPools>& threads,
    Statistics& statistics,
    const MockRedisServer& server
) {
    auto control = threads->GetSentinelThreadPool().NextThread();
    auto instance = control.RunInEvLoopSyncWithResult([&] {
        auto holder = RedisConnectionHolder::Create(
            control,
            threads->GetRedisThreadPool(),
            "test",
            "127.0.0.1",
            server.GetPort(),
            {},
            0,
            {},
            {},
            utils::RetryBudgetSettings{.enabled = false},
            statistics,
            RedisCreationSettings{ConnectionSecurity::kNone, false}
        );
        holder->EnableSubscriptions(statistics);
        return holder;
    });
    const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
    while ((!instance->GetConnection(ConnectionKind::kSubscription)->IsAvailable() ||
            !instance->GetConnection(ConnectionKind::kCommand)->IsAvailable()) &&
           !deadline.IsReached())
    {
        engine::SleepFor(10ms);
    }
    EXPECT_TRUE(instance->GetConnection(ConnectionKind::kSubscription)->IsAvailable());
    EXPECT_TRUE(instance->GetConnection(ConnectionKind::kCommand)->IsAvailable());
    return instance;
}

template <typename Predicate>
bool WaitForLoad(const SubscriptionLoadMonitor& monitor, Predicate predicate) {
    const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
    while (!predicate(monitor.GetStatistics())) {
        if (deadline.IsReached()) {
            return false;
        }
        engine::SleepFor(10ms);
    }
    return true;
}

void RunWithRedisLoopPaused(ThreadPools& threads, utils::function_ref<void()> action) {
    std::binary_semaphore resume{0};
    engine::SingleConsumerEvent paused;
    threads.GetRedisThreadPool()->NextThread().RunInEvLoopAsync([&] {
        paused.Send();
        resume.acquire();
    });
    const utils::FastScopeGuard unpause{[&]() noexcept {
        resume.release();
        threads.SynchronizeEventLoops();
    }};
    ASSERT_TRUE(paused.WaitForEventFor(utest::kMaxTestWaitTime));
    action();
}

UTEST(SubscriptionLoadMonitor, QueuedInfoReplyRetainsItsAge) {
    MockRedisServer server{"load_monitor_delayed"};
    server.RegisterPingHandler();
    const auto paused = server.RegisterPausedReplyHandler("INFO", ReplyData{"instantaneous_output_kbps:42\r\n"});
    auto threads = std::make_shared<ThreadPools>(1, 1);
    auto control = threads->GetSentinelThreadPool().NextThread();
    Statistics statistics;
    const auto instance = ConnectInstance(threads, statistics, server);
    const auto connection = instance->GetConnection(ConnectionKind::kCommand);
    auto settings = MonitorSettings();
    settings.load_poll_interval = 500ms;
    settings.load_max_age = 1s;

    std::binary_semaphore resume_sentinel{0};
    engine::SingleConsumerEvent ping_replied;
    SubscriptionLoadMonitor monitor{control, settings, [&] { return std::vector{instance}; }};
    const utils::FastScopeGuard finish_polling{[&]() noexcept {
        monitor.Stop();
        // A new INFO can already be in flight when the overdue poll runs.
        paused->ReleaseReply();
    }};
    ASSERT_TRUE(paused->WaitForRequest(utest::kMaxTestWaitTime));
    control.RunInEvLoopAsync([&] {
        paused->ReleaseReply();
        EXPECT_TRUE(resume_sentinel.try_acquire_for(utest::kMaxTestWaitTime));
    });
    // A PING on the same connection confirms the INFO reply reached the Redis callback.
    EXPECT_TRUE(connection->AsyncCommand(PrepareCommand(CmdArgs{"PING"}, [&](const CommandPtr&, ReplyPtr reply) {
        EXPECT_TRUE(reply->IsOk());
        ping_replied.Send();
    })));
    const bool received = ping_replied.WaitForEventFor(utest::kMaxTestWaitTime);
    engine::SleepFor(settings.load_max_age + 1ms);
    resume_sentinel.release();
    ASSERT_TRUE(received);

    const auto load = monitor.GetStatistics();
    EXPECT_EQ(load.errors, 0);
    EXPECT_EQ(load.valid_nodes, 0);
    EXPECT_GE(load.max_age_seconds, std::chrono::duration<double>(settings.load_max_age).count());
}

UTEST(SubscriptionLoadMonitor, CommandReconnectDoesNotRequestSubscriptionRebalance) {
    class CountingSentinel final : public Sentinel {
    public:
        using Sentinel::Sentinel;
        ~CountingSentinel() override { Stop(); }
        void NotifyInstancesChanged(size_t shard) override {
            ++notifications;
            Sentinel::NotifyInstancesChanged(shard);
        }
        std::atomic<size_t> notifications{0};
    };
    engine::SingleConsumerEvent first_poll;
    engine::SingleConsumerEvent disconnect;
    engine::SingleConsumerEvent reconnected;
    std::atomic<bool> first{true};
    ControlledInfoServer server{[&](auto& server, auto connection) {
        if (first.exchange(false)) {
            first_poll.Send();
            if (disconnect.WaitForEventFor(utest::kMaxTestWaitTime)) {
                connection->socket.Close();
            }
        } else {
            server.SendReplyData(connection, ReplyData{"instantaneous_output_kbps:42\r\n"});
            reconnected.Send();
        }
    }};
    const auto threads = std::make_shared<ThreadPools>(1, 1);
    SentinelStaticConfig config{"test", KeyShardFactory{ShardingStrategy::kRedisStandalone}, {}, {}};
    config.connection_mode = ConnectionMode::kSubscriptions;
    config.command_control.allow_reads_from_master = true;
    config.subscription_balancing = MonitorSettings();
    CountingSentinel sentinel{
        threads,
        {"standalone"},
        {ConnectionInfo{"127.0.0.1", server.GetPort(), {}}},
        "test",
        {},
        ConnectionSecurity::kNone,
        dynamic_config::GetDefaultSource(),
        config,
        {},
        0
    };
    sentinel.Start();
    ASSERT_TRUE(first_poll.WaitForEventFor(utest::kMaxTestWaitTime));
    threads->SynchronizeEventLoops();
    const auto subscription_notifications = sentinel.notifications.load();
    EXPECT_GT(subscription_notifications, 0);
    disconnect.Send();
    ASSERT_TRUE(reconnected.WaitForEventFor(utest::kMaxTestWaitTime));
    threads->SynchronizeEventLoops();
    EXPECT_EQ(sentinel.notifications.load(), subscription_notifications);
}

UTEST(SubscriptionLoadMonitor, SamplesMasterEvenWhenOrdinarySubscriptionsUseReplicas) {
    MockRedisServer master_server{"master"};
    MockRedisServer replica_server{"replica"};
    master_server.RegisterPingHandler();
    replica_server.RegisterPingHandler();
    const auto threads = std::make_shared<ThreadPools>(1, 1);
    Statistics statistics;
    const auto master = ConnectInstance(threads, statistics, master_server);
    const auto replica = ConnectInstance(threads, statistics, replica_server);
    const ClusterShard master_only{0, master, {}, std::nullopt};
    const ClusterShard replicated{1, master, {replica}, std::nullopt};
    EXPECT_EQ(master_only.GetSubscriptionLoadNodes(), std::vector{master});
    EXPECT_EQ(replicated.GetSubscriptionLoadNodes(), (std::vector{master, replica}));
    const auto ordinary_targets = replicated.GetAvailableServersWeighted(false, {});
    EXPECT_EQ(ordinary_targets.size(), 1);
    EXPECT_TRUE(ordinary_targets.count(replica->GetConnection(ConnectionKind::kSubscription)->GetServerId()));
}

UTEST(SubscriptionLoadMonitor, DiscardsPreviousPollAfterNodeReturnsOnSameConnection) {
    std::atomic<bool> first{true};
    ControlledInfoServer server{[&](auto& server, auto connection) {
        const auto reply =
            first.exchange(false)
                ? ReplyData::CreateError("ERR obsolete poll")
                : ReplyData{"instantaneous_output_kbps:42\r\n"};
        server.SendReplyData(connection, reply);
    }};
    const auto threads = std::make_shared<ThreadPools>(1, 1);
    Statistics statistics;
    const auto instance = ConnectInstance(threads, statistics, server);
    auto settings = MonitorSettings();
    settings.load_poll_interval = 500ms;
    settings.load_max_age = 10s;
    std::atomic<bool> present{false};
    SubscriptionLoadMonitor monitor{
        threads->GetSentinelThreadPool().NextThread(),
        settings,
        [&] {
            return present.load() ? std::vector{instance} : std::vector<std::shared_ptr<const RedisConnectionHolder>>{};
        }
    };
    ASSERT_NO_FATAL_FAILURE(RunWithRedisLoopPaused(*threads, [&] {
        // Queue probes for both appearances before Redis can run either command or its timeout.
        present = true;
        ASSERT_TRUE(WaitForLoad(monitor, [](const auto& stats) { return stats.nodes == 1; }));
        present = false;
        ASSERT_TRUE(WaitForLoad(monitor, [](const auto& stats) { return stats.nodes == 0; }));
        present = true;
        ASSERT_TRUE(WaitForLoad(monitor, [](const auto& stats) { return stats.nodes == 1; }));
    }));
    ASSERT_TRUE(WaitForLoad(monitor, [](const auto& stats) { return stats.valid_nodes == 1; }));
    const auto stats = monitor.GetStatistics();
    EXPECT_DOUBLE_EQ(stats.average_load, 42);
    EXPECT_EQ(stats.errors, 0);
}

UTEST(SubscriptionLoadMonitor, InfoErrorDoesNotProduceZeroLoad) {
    MockRedisServer server{"load_monitor_denied"};
    const auto ping = server.RegisterPingHandler();
    const auto info = server.RegisterErrorReplyHandler("INFO", "NOPERM INFO is disabled");
    auto threads = std::make_shared<ThreadPools>(1, 1);
    Statistics statistics;
    const auto instance = ConnectInstance(threads, statistics, server);
    SubscriptionLoadMonitor monitor{
        threads->GetSentinelThreadPool().NextThread(),
        MonitorSettings(),
        [&] { return std::vector{instance}; }
    };
    ASSERT_TRUE(info->WaitForFirstReply(utest::kMaxTestWaitTime));
    ASSERT_TRUE(WaitForLoad(monitor, [](const auto& load) { return load.errors > 0; }));
    const auto load = monitor.GetStatistics();
    EXPECT_EQ(load.nodes, 1);
    EXPECT_EQ(load.valid_nodes, 0);
    monitor.Stop();
    const auto stopped = monitor.GetStatistics();
    EXPECT_EQ(stopped.nodes, 0);
    EXPECT_GE(stopped.errors, load.errors);
}

UTEST(SubscriptionLoadMonitor, InfoTimeoutDoesNotSpendCommandRetryBudget) {
    MockRedisServer server{"load_monitor_retry_budget"};
    server.RegisterPingHandler();
    server.RegisterHandlerFunc("INFO", {"STATS"}, [&](auto connection, const auto&) {
        engine::SleepFor(100ms);
        server.SendReplyData(connection, ReplyData{"instantaneous_output_kbps:42\r\n"});
    });
    auto threads = std::make_shared<ThreadPools>(1, 1);
    Statistics statistics;
    const auto instance = ConnectInstance(threads, statistics, server);
    const auto connection = instance->GetConnection(ConnectionKind::kCommand);
    connection->SetRetryBudgetSettings(utils::RetryBudgetSettings{.max_tokens = 1});

    engine::SingleConsumerEvent ping_received;
    ASSERT_TRUE(connection->AsyncCommand(PrepareCommand(CmdArgs{"PING"}, [&](const CommandPtr&, ReplyPtr reply) {
        EXPECT_TRUE(reply->IsOk());
        ping_received.Send();
    })));
    ASSERT_TRUE(ping_received.WaitForEventFor(utest::kMaxTestWaitTime));
    ASSERT_TRUE(connection->CanRetry());

    SubscriptionLoadMonitor monitor{
        threads->GetSentinelThreadPool().NextThread(),
        MonitorSettings(),
        [&] { return std::vector{instance}; }
    };
    ASSERT_TRUE(WaitForLoad(monitor, [](const auto& load) { return load.errors > 0; }));
    EXPECT_TRUE(connection->CanRetry());
}

UTEST(SubscriptionLoadMonitor, ReconnectedCpuCounterStartsWithNewBaseline) {
    std::atomic<bool> after_disconnect{false};
    std::atomic<int> initial_requests{0};
    std::atomic<int> new_requests{0};
    engine::SingleConsumerEvent disconnect_requested;
    engine::SingleConsumerEvent initial_reply;
    engine::SingleConsumerEvent disconnected;
    engine::SingleConsumerEvent second_request;
    engine::SingleConsumerEvent release_reply;
    ControlledInfoServer server{[&](auto& server, auto connection) {
        const auto reconnected = after_disconnect.load();
        if (reconnected && ++new_requests == 2) {
            second_request.Send();
            if (!release_reply.WaitForEventFor(utest::kMaxTestWaitTime)) {
                return;
            }
        }
        server.SendReplyData(
            connection,
            ReplyData{
                reconnected ? "used_cpu_sys_main_thread:10000\r\nused_cpu_user_main_thread:0\r\n"
                            : "used_cpu_sys_main_thread:1\r\nused_cpu_user_main_thread:0\r\n"
            }
        );
        if (!reconnected && ++initial_requests == 2) {
            initial_reply.Send();
            if (disconnect_requested.WaitForEventFor(utest::kMaxTestWaitTime)) {
                after_disconnect = true;
                connection->socket.Close();
                disconnected.Send();
            }
        }
    }};
    auto threads = std::make_shared<ThreadPools>(1, 1);
    Statistics statistics;
    const auto instance = ConnectInstance(threads, statistics, server);
    auto settings = MonitorSettings();
    settings.strategy = SubscriptionBalancingStrategy::kByCpuLoad;
    settings.load_max_age = 30s;
    settings.load_poll_interval = 1s;
    SubscriptionLoadMonitor
        monitor{threads->GetSentinelThreadPool().NextThread(), settings, [&] { return std::vector{instance}; }};
    ASSERT_TRUE(initial_reply.WaitForEventFor(utest::kMaxTestWaitTime));
    const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
    while (!monitor.GetStatistics().valid_nodes && !deadline.IsReached()) {
        engine::SleepFor(10ms);
    }
    ASSERT_EQ(monitor.GetStatistics().valid_nodes, 1);
    disconnect_requested.Send();
    ASSERT_TRUE(disconnected.WaitForEventFor(utest::kMaxTestWaitTime));
    ASSERT_TRUE(second_request.WaitForEventFor(utest::kMaxTestWaitTime));
    EXPECT_TRUE(instance->GetConnection(ConnectionKind::kSubscription)->IsAvailable());
    EXPECT_EQ(monitor.GetStatistics().valid_nodes, 0);
    release_reply.Send();
    ASSERT_TRUE(WaitForLoad(monitor, [](const auto& load) { return load.valid_nodes == 1; }));
    EXPECT_DOUBLE_EQ(monitor.GetStatistics().average_load, 0);
}

UTEST(SubscriptionLoadMonitor, AggregatesLoadAcrossNodes) {
    constexpr std::size_t kNodeCount = 3;
    std::vector<std::unique_ptr<MockRedisServer>> servers;
    auto threads = std::make_shared<ThreadPools>(1, 1);
    Statistics statistics;
    std::vector<std::shared_ptr<const RedisConnectionHolder>> instances;
    for (std::size_t index = 0; index < kNodeCount; ++index) {
        auto server = std::make_unique<MockRedisServer>("load_monitor_many");
        server->RegisterPingHandler();
        server->RegisterHandlerWithConstReply(
            "INFO",
            {"STATS"},
            ReplyData{fmt::format("instantaneous_output_kbps:{}\r\n", index + 1)}
        );
        instances.push_back(ConnectInstance(threads, statistics, *server));
        servers.push_back(std::move(server));
    }
    SubscriptionLoadMonitor
        monitor{threads->GetSentinelThreadPool().NextThread(), MonitorSettings(), [&] { return instances; }};
    ASSERT_TRUE(WaitForLoad(monitor, [](const auto& load) { return load.valid_nodes == kNodeCount; }));
    const auto load = monitor.GetStatistics();
    EXPECT_EQ(load.nodes, kNodeCount);
    EXPECT_EQ(load.valid_nodes, kNodeCount);
    EXPECT_DOUBLE_EQ(load.min_load, 1);
    EXPECT_DOUBLE_EQ(load.max_load, kNodeCount);
    EXPECT_DOUBLE_EQ(load.average_load, 2);
}

UTEST(SubscriptionLoadMonitor, ShutdownWithInfoReplyPending) {
    MockRedisServer server{"load_monitor_pending"};
    server.RegisterPingHandler();
    const auto
        info = server.RegisterHandlerWithConstReply("INFO", {"STATS"}, ReplyData{"instantaneous_output_kbps:42\r\n"});
    auto threads = std::make_shared<ThreadPools>(1, 1);
    Statistics statistics;
    const auto instance = ConnectInstance(threads, statistics, server);
    ASSERT_NO_FATAL_FAILURE(RunWithRedisLoopPaused(*threads, [&] {
        // INFO is queued on the paused Redis loop. Neither its reply nor its timeout
        // can run until after the monitor is destroyed.
        SubscriptionLoadMonitor monitor{
            threads->GetSentinelThreadPool().NextThread(),
            MonitorSettings(),
            [&] { return std::vector{instance}; }
        };
        ASSERT_TRUE(WaitForLoad(monitor, [](const auto& load) { return load.nodes == 1; }));
    }));
    ASSERT_TRUE(info->WaitForFirstReply(utest::kMaxTestWaitTime));
    // Redis processes the PING after the pending INFO on this connection.
    const auto done = std::make_shared<engine::SingleConsumerEvent>();
    ASSERT_TRUE(instance->GetConnection(ConnectionKind::kCommand)
                    ->AsyncCommand(PrepareCommand(CmdArgs{"PING"}, [done](const CommandPtr&, ReplyPtr reply) {
                        EXPECT_TRUE(reply->IsOk());
                        done->Send();
                    })));
    ASSERT_TRUE(done->WaitForEventFor(utest::kMaxTestWaitTime));
    threads->SynchronizeEventLoops();
}

UTEST(SubscriptionLoadMonitor, BasicMetricsKeepPollingWithoutExportingLoad) {
    MockRedisServer server{"basic_metrics"};
    server.RegisterPingHandler();
    const auto
        info = server.RegisterHandlerWithConstReply("INFO", {"STATS"}, ReplyData{"instantaneous_output_kbps:42\r\n"});
    const auto threads = std::make_shared<ThreadPools>(1, 1);
    secdist::RedisSettings redis_settings;
    redis_settings.shards = {"standalone"};
    redis_settings.sentinels.emplace_back("127.0.0.1", server.GetPort());
    SentinelStaticConfig config{"test", KeyShardFactory{ShardingStrategy::kRedisStandalone}, {}, {}};
    config.connection_mode = ConnectionMode::kSubscriptions;
    config.subscription_balancing = MonitorSettings();
    config.subscription_balancing.metrics_level = SubscriptionBalancingMetricsLevel::kBasic;
    const auto sentinel =
        Sentinel::CreateSentinel(threads, redis_settings, "test", dynamic_config::GetDefaultSource(), config);
    ASSERT_TRUE(info->WaitForFirstReply(utest::kMaxTestWaitTime));
    EXPECT_FALSE(sentinel->GetSubscriberStatistics({}).load);
}

UTEST(SubscriptionLoadMonitor, SubscribeOnlyClientWiresMonitoringAndNoneDisablesIt) {
    for (const auto mode : {ConnectionMode::kSubscriptions, ConnectionMode::kCommandsAndSubscriptions}) {
        for (const auto strategy : {SubscriptionBalancingStrategy::kNone, SubscriptionBalancingStrategy::kByNetLoad}) {
            MockRedisServer server{"subscribe_only"};
            const auto ping = server.RegisterPingHandler();
            const auto select = server.RegisterErrorReplyHandler("SELECT", "Unexpected database index");
            const auto info =
                server.RegisterHandlerWithConstReply("INFO", {"STATS"}, ReplyData{"instantaneous_output_kbps:42\r\n"});
            auto threads = std::make_shared<ThreadPools>(1, 1);
            secdist::RedisSettings redis_settings;
            redis_settings.database_index = mode == ConnectionMode::kSubscriptions ? 7 : 0;
            redis_settings.shards = {"standalone"};
            redis_settings.sentinels.emplace_back("127.0.0.1", server.GetPort());
            SentinelStaticConfig config{"test", KeyShardFactory{ShardingStrategy::kRedisStandalone}, {}, {}};
            config.command_control.allow_reads_from_master = false;
            config.subscription_command_control.emplace().allow_reads_from_master = true;
            config.connection_mode = mode;
            config.subscription_balancing = MonitorSettings();
            config.subscription_balancing.strategy = strategy;
            config.subscription_balancing.metrics_level = SubscriptionBalancingMetricsLevel::kFull;
            const auto sentinel =
                Sentinel::CreateSentinel(threads, redis_settings, "test", dynamic_config::GetDefaultSource(), config);
            sentinel->WaitConnectedDebug(true, ConnectionKind::kSubscription);
            EXPECT_EQ(select->GetReplyCount(), 0);
            const PubsubMetricsSettings metrics_settings;
            if (strategy == SubscriptionBalancingStrategy::kNone) {
                const auto stats = sentinel->GetSubscriberStatistics(metrics_settings);
                EXPECT_FALSE(stats.load);
                EXPECT_EQ(info->GetReplyCount(), 0);
            } else {
                ASSERT_TRUE(info->WaitForFirstReply(utest::kMaxTestWaitTime));
                const auto stats = sentinel->GetSubscriberStatistics(metrics_settings);
                EXPECT_TRUE(stats.load);
            }
        }
    }
}

}  // namespace
}  // namespace storages::redis::impl

USERVER_NAMESPACE_END
