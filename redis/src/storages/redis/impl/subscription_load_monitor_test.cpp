#include "subscription_load_monitor.hpp"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <semaphore>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include <userver/dynamic_config/test_helpers.hpp>
#include <userver/engine/deadline.hpp>
#include <userver/engine/single_consumer_event.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/storages/redis/exception.hpp>
#include <userver/storages/redis/reply.hpp>
#include <userver/utest/utest.hpp>
#include <userver/utils/fast_scope_guard.hpp>
#include <userver/utils/function_ref.hpp>
#include <userver/utils/retry_budget.hpp>

#include <storages/redis/impl/cluster_shard.hpp>
#include <storages/redis/impl/cluster_slots_query.hpp>
#include <storages/redis/impl/cmd_args.hpp>
#include <storages/redis/impl/command.hpp>
#include <storages/redis/impl/connection_kind.hpp>
#include <storages/redis/impl/keyshard.hpp>
#include <storages/redis/impl/mock_server_test.hpp>
#include <storages/redis/impl/redis.hpp>
#include <storages/redis/impl/redis_connection_holder.hpp>
#include <storages/redis/impl/redis_stats.hpp>
#include <storages/redis/impl/sentinel.hpp>
#include <storages/redis/impl/subscription_storage.hpp>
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
    settings.rebalance_interval = 40ms;
    return settings;
}

template <typename Client = Sentinel>
Client MakeUnstartedSentinel(
    const std::shared_ptr<ThreadPools>& threads,
    const std::string& shard,
    const MockRedisServer& server,
    SentinelStaticConfig config
) {
    return Client{
        threads,
        {shard},
        {ConnectionInfo{"127.0.0.1", server.GetPort(), {}}},
        "test",
        {},
        ConnectionSecurity::kNone,
        dynamic_config::GetDefaultSource(),
        std::move(config),
        {},
        0
    };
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

void RegisterSubscriberPingHandlers(MockRedisServer& server) {
    const std::string ping_channel{CmdWithArgs::kSubscriberPingChannelName};
    server
        .RegisterHandlerWithConstReply("SUBSCRIBE", {ping_channel}, ReplyData::Array{{"subscribe"}, {ping_channel}, 2});
    server.RegisterHandlerWithConstReply(
        "UNSUBSCRIBE",
        {ping_channel},
        ReplyData::Array{{"unsubscribe"}, {ping_channel}, 1}
    );
}

bool WaitForSubscriptionAck(const Sentinel& sentinel, const std::string& channel) {
    const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
    do {
        const auto stats = sentinel.GetSubscriberStatistics({});
        for (const auto& [_, shard] : stats.by_shard) {
            const auto it = shard.by_channel.find(channel);
            if (it != shard.by_channel.end() && it->second.server_id && !it->second.server_id->IsAny()) {
                return true;
            }
        }
        engine::SleepFor(10ms);
    } while (!deadline.IsReached());
    return false;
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

TEST(SubscriptionLoadSchedule, WakesForEachDeadlineAndSkipsMissedCycles) {
    const SubscriptionLoadSchedule::Clock::time_point start{};
    auto settings = MonitorSettings();
    settings.load_poll_interval = 5s;
    settings.rebalance_interval = 5s;
    SubscriptionLoadSchedule schedule{start + 5100ms, start + 5900ms};

    EXPECT_EQ(schedule.NextDeadline(), start + 5100ms);
    const auto poll = schedule.Advance(schedule.NextDeadline(), settings);
    EXPECT_TRUE(poll.poll);
    EXPECT_FALSE(poll.rebalance);
    EXPECT_EQ(schedule.NextDeadline(), start + 5900ms);
    const auto rebalance = schedule.Advance(schedule.NextDeadline(), settings);
    EXPECT_FALSE(rebalance.poll);
    EXPECT_TRUE(rebalance.rebalance);

    const auto late = start + 1min;
    const auto both = schedule.Advance(late, settings);
    EXPECT_TRUE(both.poll);
    EXPECT_TRUE(both.rebalance);
    EXPECT_GE(schedule.NextDeadline(), late + 5s);
}

TEST(SubscriptionLoadSchedule, DeadlinesSaturateAtClockMaximum) {
    using Clock = SubscriptionLoadSchedule::Clock;
    auto settings = MonitorSettings();
    settings.rebalance_interval = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::duration::max());
    const auto now = Clock::time_point::max() - 1ms;
    SubscriptionLoadSchedule schedule{now, now};

    const auto due = schedule.Advance(now, settings);
    EXPECT_TRUE(due.poll);
    EXPECT_TRUE(due.rebalance);
    EXPECT_EQ(schedule.next_poll, Clock::time_point::max());
    EXPECT_EQ(schedule.next_rebalance, Clock::time_point::max());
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
    settings.rebalance_interval = 2s;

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
    auto sentinel = MakeUnstartedSentinel<CountingSentinel>(threads, "standalone", server, std::move(config));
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
    settings.rebalance_interval = settings.load_poll_interval;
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
    server.RegisterPingHandler();
    const auto info = server.RegisterErrorReplyHandler("INFO", "NOPERM INFO is disabled");
    auto threads = std::make_shared<ThreadPools>(1, 1);
    Statistics statistics;
    const auto instance = ConnectInstance(threads, statistics, server);
    engine::SingleConsumerEvent cycle;
    SubscriptionLoadMonitor monitor{
        threads->GetSentinelThreadPool().NextThread(),
        MonitorSettings(),
        [&] { return std::vector{instance}; },
        [&](const auto& loads, auto) {
            EXPECT_TRUE(loads.empty());
            cycle.Send();
        }
    };
    ASSERT_TRUE(info->WaitForFirstReply(utest::kMaxTestWaitTime));
    ASSERT_TRUE(WaitForLoad(monitor, [](const auto& stats) { return stats.errors > 0; }));
    // Ignore cycles that ran before the monitor processed the failed INFO.
    cycle.Reset();
    ASSERT_TRUE(cycle.WaitForEventFor(utest::kMaxTestWaitTime));
    const auto load = monitor.GetStatistics();
    EXPECT_EQ(load.nodes, 1);
    EXPECT_EQ(load.valid_nodes, 0);
    monitor.Stop();
    const auto stopped = monitor.GetStatistics();
    EXPECT_EQ(stopped.nodes, 0);
    EXPECT_EQ(stopped.valid_nodes, 0);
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
    settings.rebalance_interval = 1s;
    engine::SingleConsumerEvent reconnected;
    SubscriptionLoadMonitor monitor{
        threads->GetSentinelThreadPool().NextThread(),
        settings,
        [&] { return std::vector{instance}; },
        [&](const auto& loads, auto) {
            if (loads.contains(instance->GetConnection(ConnectionKind::kSubscription)->GetServerId())) {
                EXPECT_DOUBLE_EQ(
                    loads.at(instance->GetConnection(ConnectionKind::kSubscription)->GetServerId()).load,
                    0
                );
                if (new_requests >= 2) {
                    reconnected.Send();
                }
            }
        }
    };
    ASSERT_TRUE(initial_reply.WaitForEventFor(utest::kMaxTestWaitTime));
    ASSERT_TRUE(WaitForLoad(monitor, [](const auto& stats) { return stats.valid_nodes == 1; }));
    disconnect_requested.Send();
    ASSERT_TRUE(disconnected.WaitForEventFor(utest::kMaxTestWaitTime));
    ASSERT_TRUE(second_request.WaitForEventFor(utest::kMaxTestWaitTime));
    EXPECT_TRUE(instance->GetConnection(ConnectionKind::kSubscription)->IsAvailable());
    EXPECT_EQ(monitor.GetStatistics().valid_nodes, 0);
    release_reply.Send();
    ASSERT_TRUE(reconnected.WaitForEventFor(utest::kMaxTestWaitTime));
    EXPECT_DOUBLE_EQ(monitor.GetStatistics().average_load, 0);
}

UTEST(SubscriptionLoadMonitor, SubscriptionReconnectUpdatesLoadIdWithoutReplacingCommandConnection) {
    ControlledInfoServer server{[](auto& server, auto connection) {
        server.SendReplyData(connection, ReplyData{"instantaneous_output_kbps:42\r\n"});
    }};
    auto threads = std::make_shared<ThreadPools>(1, 1);
    Statistics statistics;
    const auto instance = ConnectInstance(threads, statistics, server);
    const auto old_subscription = instance->GetConnection(ConnectionKind::kSubscription);
    const auto old_id = old_subscription->GetServerId();
    const auto command_id = instance->GetConnection(ConnectionKind::kCommand)->GetServerId();
    engine::SingleConsumerEvent sampled;
    engine::SingleConsumerEvent reconnected;
    SubscriptionLoadMonitor monitor{
        threads->GetSentinelThreadPool().NextThread(),
        MonitorSettings(),
        [&] { return std::vector{instance}; },
        [&](const auto& loads, auto) {
            const auto subscription = instance->GetConnection(ConnectionKind::kSubscription);
            if (subscription->GetServerId() == old_id) {
                if (loads.contains(old_id)) {
                    sampled.Send();
                }
            } else {
                EXPECT_FALSE(loads.contains(old_id));
                if (loads.contains(subscription->GetServerId())) {
                    EXPECT_DOUBLE_EQ(loads.at(subscription->GetServerId()).load, 42);
                    reconnected.Send();
                }
            }
        }
    };
    ASSERT_TRUE(sampled.WaitForEventFor(utest::kMaxTestWaitTime));
    CommandControl quit_control{1s, 1s, 1};
    quit_control.account_in_statistics = false;
    ASSERT_TRUE(old_subscription
                    ->AsyncCommand(PrepareCommand(CmdArgs{"QUIT"}, [](const CommandPtr&, ReplyPtr) {}, quit_control)));
    ASSERT_TRUE(reconnected.WaitForEventFor(utest::kMaxTestWaitTime));
    EXPECT_EQ(instance->GetConnection(ConnectionKind::kCommand)->GetServerId(), command_id);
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
    engine::SingleConsumerEvent sampled;
    SubscriptionLoadMonitor monitor{
        threads->GetSentinelThreadPool().NextThread(),
        MonitorSettings(),
        [&] { return instances; },
        [&](const auto& loads, auto) {
            if (loads.size() == kNodeCount) {
                for (std::size_t index = 0; index < kNodeCount; ++index) {
                    EXPECT_DOUBLE_EQ(
                        loads.at(instances[index]->GetConnection(ConnectionKind::kSubscription)->GetServerId()).load,
                        index + 1
                    );
                }
                sampled.Send();
            }
        }
    };
    ASSERT_TRUE(sampled.WaitForEventFor(utest::kMaxTestWaitTime));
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
    const auto stats = sentinel->GetSubscriberStatistics({});
    EXPECT_FALSE(stats.completed_load_migrations);
    EXPECT_FALSE(stats.balancing_details);
    EXPECT_FALSE(stats.load);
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
            if (strategy == SubscriptionBalancingStrategy::kNone) {
                const auto stats = sentinel->GetSubscriberStatistics({});
                EXPECT_FALSE(stats.completed_load_migrations);
                EXPECT_FALSE(stats.balancing_details);
                EXPECT_FALSE(stats.load);
                EXPECT_EQ(info->GetReplyCount(), 0);
            } else {
                ASSERT_TRUE(info->WaitForFirstReply(utest::kMaxTestWaitTime));
                const auto stats = sentinel->GetSubscriberStatistics({});
                EXPECT_FALSE(stats.completed_load_migrations);
                EXPECT_FALSE(stats.balancing_details);
                EXPECT_TRUE(stats.load);
            }
        }
    }
}

UTEST(SubscriptionLoadMonitor, SentinelMonitorsLoadAndRebalancesByReplicaAvailability) {
    const std::string host = "127.0.0.1";
    MockRedisServer discovery{"sentinel"};
    MockRedisServer master{"master"};
    MockRedisServer replica{"replica"};
    discovery.RegisterPingHandler();
    discovery.RegisterSentinelMastersHandler({{"shard", host, master.GetPort()}});
    discovery.RegisterSentinelSlavesHandler("shard", {});
    for (auto* server : {&master, &replica}) {
        server->RegisterPingHandler();
        RegisterSubscriberPingHandlers(*server);
    }
    master.RegisterHandlerWithConstReply("INFO", {"STATS"}, ReplyData{"instantaneous_output_kbps:0\r\n"});
    const auto replica_polls =
        replica.RegisterHandlerWithConstReply("INFO", {"STATS"}, ReplyData{"instantaneous_output_kbps:100\r\n"});
    const ReplyData subscribed{ReplyData::Array{{"subscribe"}, {"channel"}, 1}};
    const ReplyData unsubscribed{ReplyData::Array{{"unsubscribe"}, {"channel"}, 0}};
    const auto master_subscribes = master.RegisterHandlerWithConstReply("SUBSCRIBE", {"channel"}, subscribed);
    replica.RegisterHandlerWithConstReply("SUBSCRIBE", {"channel"}, subscribed);
    const auto master_cleanup = master.RegisterHandlerWithConstReply("UNSUBSCRIBE", {"channel"}, unsubscribed);
    replica.RegisterHandlerWithConstReply("UNSUBSCRIBE", {"channel"}, unsubscribed);

    const auto threads = std::make_shared<ThreadPools>(1, 1);
    SentinelStaticConfig config{"test", KeyShardFactory{ShardingStrategy::kKeyShardTaximeterCrc32}, {}, {}};
    config.connection_mode = ConnectionMode::kSubscriptions;
    config.subscription_command_control.emplace().allow_reads_from_master = true;
    config.subscription_balancing = MonitorSettings();
    config.subscription_balancing.metrics_level = SubscriptionBalancingMetricsLevel::kFull;
    config.subscription_balancing.migration_probability = 1;
    config.subscription_balancing.migration_probability_half_excess_percent = 0.001;
    auto sentinel = MakeUnstartedSentinel(threads, "shard", discovery, std::move(config));
    sentinel.SetRebalanceMinInterval(10ms);
    sentinel.Start();
    sentinel.WaitConnectedDebug(true, ConnectionKind::kSubscription);
    auto token = sentinel.Subscribe("channel", [](const auto&, const auto&) { return Sentinel::Outcome::kOk; });
    ASSERT_TRUE(WaitForSubscriptionAck(sentinel, "channel"));

    CommandControl replicas_only;
    replicas_only.allow_reads_from_master = false;
    sentinel.SetSubscriberDefaultCommandControl(replicas_only);
    discovery.RegisterSentinelSlavesHandler("shard", {{"replica", host, replica.GetPort()}});
    sentinel.ForceUpdateHosts();
    const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
    while (!deadline.IsReached()) {
        const auto load = sentinel.GetSubscriberStatistics({}).load;
        ASSERT_TRUE(load);
        if (load->valid_nodes == 2) {
            break;
        }
        engine::SleepFor(10ms);
    }
    ASSERT_EQ(sentinel.GetSubscriberStatistics({}).load->valid_nodes, 2);
    // Deliver an availability notification against the snapshot containing both connections.
    threads->GetSentinelThreadPool().NextThread().RunInEvLoopSyncWithResult([&] { sentinel.NotifyInstancesChanged(0); }
    );
    ASSERT_TRUE(master_cleanup->WaitForFirstReply(utest::kMaxTestWaitTime));

    CommandControl allow_master;
    allow_master.allow_reads_from_master = true;
    sentinel.SetSubscriberDefaultCommandControl(allow_master);
    // Both nodes are now eligible. Eight INFO polls span multiple configured rebalance intervals.
    const auto polls_before = replica_polls->GetReplyCount();
    const auto sampling_deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
    while (replica_polls->GetReplyCount() < polls_before + 8 && !sampling_deadline.IsReached()) {
        engine::SleepFor(10ms);
    }
    ASSERT_GE(replica_polls->GetReplyCount(), polls_before + 8);
    EXPECT_EQ(master_subscribes->GetReplyCount(), 1);
    const auto stats = sentinel.GetSubscriberStatistics({});
    ASSERT_TRUE(stats.load);
    EXPECT_DOUBLE_EQ(stats.load->min_load, 0);
    EXPECT_DOUBLE_EQ(stats.load->max_load, 100);
    EXPECT_FALSE(stats.completed_load_migrations);
    EXPECT_FALSE(stats.balancing_details);
    const auto id = stats.by_shard.at("shard").by_channel.at("channel").server_id;
    ASSERT_TRUE(id);
    EXPECT_EQ(id->GetDescription(), fmt::format("{}:{}", host, replica.GetPort()));
}

class SlotMigrationTest : public ::testing::Test {
protected:
    static constexpr int kSlots = kClusterHashSlots;

    void SetUp() override {
        const std::string host = "127.0.0.1";
        const auto source_port = source->GetPort();
        const auto target_port = target.GetPort();
        const auto cluster_nodes =
            fmt::format("source {}:{}@16379 master\ntarget {}:{}@16379 master\n", host, source_port, host, target_port);
        for (auto* node : {source.get(), &target}) {
            node->RegisterPingHandler();
            RegisterSubscriberPingHandlers(*node);
            node->RegisterStatusReplyHandler("READONLY", "OK");
            node->RegisterHandlerWithConstReply("INFO", {"STATS"}, ReplyData{"instantaneous_output_kbps:0\r\n"});
            node->RegisterHandlerWithConstReply("CLUSTER", {"NODES"}, ReplyData{cluster_nodes});
            node->RegisterHandlerFunc(
                "CLUSTER",
                {"SLOTS"},
                [this, node, host, source_port, target_port](auto connection, const auto&) {
                    const int split = first_target_slot.load();
                    ReplyData::Array slots;
                    if (split > 0) {
                        slots.emplace_back(ReplyData::Array{0, split - 1, ReplyData::Array{host, source_port}});
                    }
                    if (split < kSlots) {
                        slots.emplace_back(ReplyData::Array{split, kSlots - 1, ReplyData::Array{host, target_port}});
                    }
                    node->SendReplyData(connection, ReplyData{std::move(slots)});
                }
            );
        }
    }

    auto Connect() {
        auto threads = std::make_shared<ThreadPools>(1, 1);
        secdist::RedisSettings settings;
        settings.sentinels.emplace_back("127.0.0.1", source->GetPort());
        settings.shards = {"test"};
        SentinelStaticConfig config{"test", KeyShardFactory{ShardingStrategy::kRedisCluster}, {}, {}};
        config.connection_mode = ConnectionMode::kCommandsAndSubscriptions;
        config.subscription_balancing = MonitorSettings();
        config.subscription_balancing.migration_probability = 0;
        auto sentinel = Sentinel::CreateSentinel(threads, settings, "test", dynamic_config::GetDefaultSource(), config);
        sentinel->WaitConnectedDebug(true, ConnectionKind::kSubscription);

        return sentinel;
    }

    std::atomic<int> first_target_slot{kSlots};
    std::unique_ptr<MockRedisServer> source = std::make_unique<MockRedisServer>("source");
    MockRedisServer target{"target"};
};

UTEST_F(SlotMigrationTest, UnsubscribesFromConnectedNodeAfterItsLastSlotMoves) {
    source->RegisterHandlerWithConstReply("SUBSCRIBE", {"channel"}, ReplyData::Array{{"subscribe"}, {"channel"}, 1});
    const auto source_unsubscribe = source->RegisterHandlerWithConstReply(
        "UNSUBSCRIBE",
        {"channel"},
        ReplyData::Array{{"unsubscribe"}, {"channel"}, 0}
    );
    const auto target_subscribe =
        target.RegisterHandlerWithConstReply("SUBSCRIBE", {"channel"}, ReplyData::Array{{"subscribe"}, {"channel"}, 1});
    const auto target_unsubscribe = target.RegisterHandlerWithConstReply(
        "UNSUBSCRIBE",
        {"channel"},
        ReplyData::Array{{"unsubscribe"}, {"channel"}, 0}
    );

    const auto sentinel = Connect();
    auto token = sentinel->Subscribe("channel", [](const auto&, const auto&) { return Sentinel::Outcome::kOk; });
    ASSERT_TRUE(WaitForSubscriptionAck(*sentinel, "channel"));
    first_target_slot = 0;
    sentinel->ForceUpdateHosts();
    ASSERT_TRUE(target_subscribe->WaitForFirstReply(utest::kMaxTestWaitTime));
    ASSERT_TRUE(source_unsubscribe->WaitForFirstReply(utest::kMaxTestWaitTime));
    token.Unsubscribe();
    EXPECT_TRUE(target_unsubscribe->WaitForFirstReply(utest::kMaxTestWaitTime));
}

UTEST_F(SlotMigrationTest, GlobalSubscriptionResumesOnAnotherMasterWithoutTopologyChange) {
    first_target_slot = kSlots / 2;
    const ReplyData subscribed{ReplyData::Array{{"subscribe"}, {"channel"}, 1}};
    const auto initial = source->RegisterHandlerWithConstReply("SUBSCRIBE", {"channel"}, subscribed);
    target.RegisterHandlerFunc("SUBSCRIBE", {"channel"}, [this, subscribed](auto connection, const auto&) {
        target.SendReplyData(connection, subscribed);
        target.SendReplyData(connection, ReplyData::Array{{"message"}, {"channel"}, {"after disconnect"}});
    });
    const auto cleanup = target.RegisterHandlerWithConstReply(
        "UNSUBSCRIBE",
        {"channel"},
        ReplyData::Array{{"unsubscribe"}, {"channel"}, 0}
    );

    engine::SingleConsumerEvent delivered;
    const auto sentinel = Connect();
    CommandControl control;
    control.force_request_to_master = true;
    // Disconnect while a transport retry would still be possible.
    control.max_retries = 4;
    control.timeout_all = 10s;
    auto token = sentinel->Subscribe(
        "channel",
        [&](const auto&, const auto& message) {
            if (message == "after disconnect") {
                delivered.Send();
            }
            return Sentinel::Outcome::kOk;
        },
        control
    );
    ASSERT_TRUE(WaitForSubscriptionAck(*sentinel, "channel"));
    ASSERT_EQ(initial->GetReplyCount(), 1);

    // Both masters still own their original slots in CLUSTER SLOTS.
    source.reset();
    ASSERT_TRUE(delivered.WaitForEventFor(utest::kMaxTestWaitTime));
    // The first message can arrive even if the FSM rejects the new master's ACK.
    const auto stats = sentinel->GetSubscriberStatistics({});
    ASSERT_FALSE(stats.by_shard.empty());
    const auto id = stats.by_shard.begin()->second.by_channel.at("channel").server_id;
    ASSERT_TRUE(id);
    EXPECT_EQ(id->GetDescription(), fmt::format("127.0.0.1:{}", target.GetPort()));
    EXPECT_EQ(cleanup->GetReplyCount(), 0);
    token.Unsubscribe();
    EXPECT_TRUE(cleanup->WaitForFirstReply(utest::kMaxTestWaitTime));
}

UTEST_F(SlotMigrationTest, RejectsForcedShardBeforeReregisteringDuringUnsubscribe) {
    // Older hiredis versions only deliver the unsubscribe ACK to the original callback for classic Pub/Sub.
    const ReplyData subscribed{ReplyData::Array{{"subscribe"}, {"channel"}, 1}};
    source->RegisterHandlerWithConstReply("SUBSCRIBE", {"channel"}, subscribed);
    const auto
        cleanup = source->RegisterPausedReplyHandler("UNSUBSCRIBE", ReplyData::Array{{"unsubscribe"}, {"channel"}, 0});
    const auto sentinel = Connect();
    const auto callback = [](const auto&, const auto&) { return Sentinel::Outcome::kOk; };
    auto first = sentinel->Subscribe("channel", callback);
    ASSERT_TRUE(WaitForSubscriptionAck(*sentinel, "channel"));

    const auto replacement = source->RegisterHandlerWithConstReply("SUBSCRIBE", {"channel"}, subscribed);
    const utils::FastScopeGuard release{[&]() noexcept { cleanup->ReleaseReply(); }};
    first.Unsubscribe();
    ASSERT_TRUE(cleanup->WaitForRequest(utest::kMaxTestWaitTime));
    CommandControl invalid;
    invalid.force_shard_idx = 0;
    UASSERT_THROW(sentinel->Subscribe("channel", callback, invalid), InvalidArgumentException);
    UASSERT_THROW(sentinel->Ssubscribe("channel", callback, invalid), InvalidArgumentException);
    UASSERT_THROW(sentinel->SetSubscriberDefaultCommandControl(invalid), InvalidArgumentException);

    auto second = sentinel->Subscribe("channel", callback);
    cleanup->ReleaseReply();
    ASSERT_TRUE(replacement->WaitForFirstReply(utest::kMaxTestWaitTime));
    EXPECT_TRUE(WaitForSubscriptionAck(*sentinel, "channel"));
}

UTEST_F(SlotMigrationTest, FollowsSingleSlotWhileBothMastersStayConnected) {
    const auto slot = static_cast<int>(HashSlot("channel"));
    first_target_slot = slot + 1;
    const ReplyData subscribed{ReplyData::Array{{"ssubscribe"}, {"channel"}, 1}};
    const ReplyData unsubscribed{ReplyData::Array{{"sunsubscribe"}, {"channel"}, 0}};
    source->RegisterHandlerWithConstReply("SSUBSCRIBE", {"channel"}, subscribed);
    const auto cleanup = source->RegisterHandlerWithConstReply("SUNSUBSCRIBE", {"channel"}, unsubscribed);
    const auto pending = target.RegisterPausedReplyHandler("SSUBSCRIBE", subscribed);
    target.RegisterHandlerWithConstReply("SUNSUBSCRIBE", {"channel"}, unsubscribed);
    const auto sentinel = Connect();
    auto token = sentinel->Ssubscribe("channel", [](const auto&, const auto&) { return Sentinel::Outcome::kOk; });
    ASSERT_TRUE(WaitForSubscriptionAck(*sentinel, "channel"));
    CommandControl group;
    group.force_request_to_master = true;
    sentinel->SetSubscriberDefaultCommandControl(group);

    const utils::FastScopeGuard release{[&]() noexcept { pending->ReleaseReply(); }};
    first_target_slot = slot;
    sentinel->ForceUpdateHosts();
    ASSERT_TRUE(pending->WaitForRequest(utest::kMaxTestWaitTime));
    EXPECT_EQ(cleanup->GetReplyCount(), 0);
    pending->ReleaseReply();
    EXPECT_TRUE(cleanup->WaitForFirstReply(utest::kMaxTestWaitTime));
}

}  // namespace
}  // namespace storages::redis::impl

USERVER_NAMESPACE_END
