#include "cluster_subscription_storage.hpp"
#include "sentinel.hpp"
#include "sentinel_impl.hpp"
#include "subscription_storage.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <array>
#include <chrono>
#include <cstdint>
#include <engine/ev/thread_control.hpp>
#include <engine/ev/thread_pool.hpp>
#include <engine/ev/thread_pool_config.hpp>
#include <memory>
#include <storages/redis/impl/cluster_topology.hpp>
#include <storages/redis/impl/keyshard.hpp>
#include <storages/redis/impl/mock_server_test.hpp>
#include <storages/redis/impl/redis_connection_holder.hpp>
#include <storages/redis/impl/redis_stats.hpp>
#include <storages/redis/impl/thread_pools.hpp>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include "command.hpp"
#include "userver/engine/deadline.hpp"
#include "userver/engine/single_consumer_event.hpp"
#include "userver/engine/sleep.hpp"
#include "userver/engine/task/cancel.hpp"
#include "userver/engine/task/current_task.hpp"
#include "userver/server/request/task_inherited_data.hpp"
#include "userver/storages/redis/command_control.hpp"
#include "userver/storages/redis/exception.hpp"
#include "userver/storages/redis/reply.hpp"
#include "userver/utest/utest.hpp"

USERVER_NAMESPACE_BEGIN

namespace {

storages::redis::ServerId MakeServerId(std::string description) {
    auto ret = storages::redis::ServerId::Generate();
    ret.SetDescription(std::move(description));
    return ret;
}

storages::redis::CommandControl MasterOnly() {
    storages::redis::CommandControl control;
    control.force_request_to_master = true;
    return control;
}

enum class CommandFate { kSent, kDroppedByDeadline };

/// Mirrors Sentinel::AsyncCommand() (throws in a cancelled task) and SentinelImpl::AsyncCommand()
/// (silently drops the command once the inherited deadline has expired)
CommandFate SentinelCommandFate() {
    if (!engine::current_task::IsTaskProcessorThread()) {
        return CommandFate::kSent;
    }
    if (engine::current_task::ShouldCancel()) {
        throw storages::redis::RequestCancelledException("task cancellation");
    }
    const auto deadline = server::request::GetTaskInheritedDeadline();
    if (deadline.IsReachable() && deadline.IsReached()) {
        return CommandFate::kDroppedByDeadline;
    }
    return CommandFate::kSent;
}

struct LoadTopologySettings {
    bool enable_second_shard_subscriptions{true};
    storages::redis::impl::SubscriptionRecoverySettings recovery{};
};

class SubscriptionTest : public ::testing::Test {
public:
    using Storage = storages::redis::impl::ClusterSubscriptionStorage;
    using Clock = std::chrono::steady_clock;

    // Load balancing uses a later time so newly registered subscriptions have passed their cooldown.
    const Clock::time_point balance_time_{Clock::now() + std::chrono::minutes{1}};

    static void SetUpTestSuite() {}

    static void TearDownTestSuite() {}

    void SetUp() override { InitStorage({}); }

    void TearDown() override {
        ResetTokens();
        storage_->Stop();
    }

    void InitStorage(
        Storage::TopologyProvider topology,
        storages::redis::impl::SubscriptionRecoverySettings recovery = {}
    ) {
        storage_ = std::make_unique<Storage>(sentinel_thread_, kShardsCount_, std::move(topology), recovery);
        auto sharded_subscribe_callback = [&](const std::string& /*channel*/, storages::redis::impl::CommandPtr cmd) {
            ASSERT_TRUE(cmd->control.force_server_id);
            const auto& host = cmd->control.force_server_id->GetDescription();
            cmds_.push_back(cmd);
            sharded_subscribe_.Send();
            if (!host.empty()) {
                ssubscriptions_by_host_[host]++;
            }
        };
        auto sharded_unsubscribe_callback = [&](const std::string& channel, storages::redis::impl::CommandPtr cmd) {
            if (SentinelCommandFate() == CommandFate::kDroppedByDeadline) {
                return;
            }
            ASSERT_TRUE(cmd->control.force_server_id);
            sunsubscribed_channels_.push_back(channel);
            const auto& host = cmd->control.force_server_id->GetDescription();
            if (!host.empty()) {
                ssubscriptions_by_host_[host]--;
            }
        };

        auto subscribe_callback = [&](size_t /*shard_idx*/, storages::redis::impl::CommandPtr cmd) {
            ASSERT_TRUE(cmd->control.force_server_id);
            const auto& host = cmd->control.force_server_id->GetDescription();

            cmds_.push_back(cmd);

            if (!host.empty()) {
                subscriptions_by_host_[host]++;
            }
        };
        auto unsubscribe_callback = [&](size_t /*shard_idx*/, storages::redis::impl::CommandPtr cmd) {
            if (SentinelCommandFate() == CommandFate::kDroppedByDeadline) {
                return;
            }
            ASSERT_TRUE(cmd->control.force_server_id);
            const auto& host = cmd->control.force_server_id->GetDescription();
            if (!host.empty()) {
                subscriptions_by_host_[host]--;
            }
        };
        storage_->SetSubscribeCallback(subscribe_callback);
        storage_->SetUnsubscribeCallback(unsubscribe_callback);
        storage_->SetShardedSubscribeCallback(sharded_subscribe_callback);
        storage_->SetShardedUnsubscribeCallback(sharded_unsubscribe_callback);
    }

    void Subscribe(const std::string& channel_name, storages::redis::CommandControl control = {}) {
        auto message_callback = [](const std::string& /*channel*/, const std::string& /*message*/) {
            return storages::redis::impl::Sentinel::Outcome::kOk;
        };
        auto token = storage_->Subscribe(channel_name, message_callback, control);
        tokens_.push_back(std::move(token));
    }

    void Psubscribe(const std::string& pattern) {
        tokens_.push_back(storage_->Psubscribe(
            pattern,
            [](const auto&, const auto&, const auto&) { return storages::redis::impl::Sentinel::Outcome::kOk; },
            {}
        ));
    }

    void InitLoadTopology(LoadTopologySettings settings = {}) {
        InitStorage([this] { return load_topology_.Read(); }, settings.recovery);
        using storages::redis::impl::ConnectionInfoInt;
        using storages::redis::impl::RedisConnectionHolder;
        topology_threads_ = std::make_shared<storages::redis::impl::ThreadPools>(1, 1);
        topology_servers_.reserve(kLoadNodeCount);
        std::vector<ConnectionInfoInt> infos;
        infos.reserve(kLoadNodeCount);
        for (std::size_t index = 0; index < kLoadNodeCount; ++index) {
            auto& server = topology_servers_.emplace_back(std::make_unique<MockRedisServer>("load_node"));
            server->RegisterPingHandler();
            const auto port = server->GetPort();
            auto control = topology_threads_->GetSentinelThreadPool().NextThread();
            const bool enable_subscriptions = index < 2 || settings.enable_second_shard_subscriptions;
            auto holder = control.RunInEvLoopSyncWithResult([&] {
                auto node = RedisConnectionHolder::Create(
                    control,
                    topology_threads_->GetRedisThreadPool(),
                    "test",
                    "127.0.0.1",
                    port,
                    {},
                    0,
                    {},
                    {},
                    {},
                    node_statistics_,
                    RedisConnectionHolder::makeSentinelNodeRedisCreationSettings()
                );
                if (enable_subscriptions) {
                    node->EnableSubscriptions(node_statistics_);
                }
                return node;
            });
            ASSERT_TRUE(server->WaitForFirstPingReply(utest::kMaxTestWaitTime));
            if (enable_subscriptions) {
                ASSERT_NO_FATAL_FAILURE(WaitForLoadNode(*holder, index));
            }
            if (index == 2) {
                second_shard_master_ = holder;
            }
            topology_nodes_.InsertOrAssign("127.0.0.1:" + std::to_string(port), std::move(holder));
            infos.emplace_back(storages::redis::ConnectionInfo{"127.0.0.1", port, {}});
        }
        topology_infos_ =
            {{infos[0], {infos[1]}, {{0, storages::redis::impl::kClusterHashSlots - 1}}}, {infos[2], {infos[3]}, {}}};
        UpdateTopology();
    }

    void WaitForLoadNode(const storages::redis::impl::RedisConnectionHolder& holder, std::size_t index) {
        const auto instance = holder.GetConnection(storages::redis::impl::ConnectionKind::kSubscription);
        const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
        while (!instance->IsAvailable() && !deadline.IsReached()) {
            engine::SleepFor(std::chrono::milliseconds{10});
        }
        ASSERT_TRUE(instance->IsAvailable());
        server_ids_[index] = instance->GetServerId();
    }

    void DisconnectLoadNode(std::size_t index) {
        const auto holder = topology_nodes_.Get(server_ids_.at(index).GetDescription());
        ASSERT_TRUE(holder);
        const auto connection = holder->GetConnection(storages::redis::impl::ConnectionKind::kSubscription);
        topology_servers_.at(index).reset();
        const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
        while (connection->IsAvailable() && !deadline.IsReached()) {
            engine::SleepFor(std::chrono::milliseconds{10});
        }
        ASSERT_FALSE(connection->IsAvailable());
    }

    void ConnectSecondShardMaster() {
        topology_threads_->GetSentinelThreadPool().NextThread().RunInEvLoopSyncWithResult([&] {
            second_shard_master_->EnableSubscriptions(node_statistics_);
        });
        ASSERT_NO_FATAL_FAILURE(WaitForLoadNode(*second_shard_master_, 2));
    }

    void UseTwoReplicas() {
        topology_infos_[0].slaves.push_back(topology_infos_[1].slaves.front());
        topology_infos_[1].slaves.clear();
    }

    void PromoteReplica(std::size_t index) {
        auto& shard = topology_infos_[0];
        std::swap(shard.master, shard.slaves.at(index));
    }

    void PromoteReplicaWithoutOldMaster() {
        PromoteReplica(0);
        topology_infos_[0].slaves.clear();
        UpdateTopology(Clock::now());
    }

    void UseColdSecondShard() { node_loads_ = {80, 80, 20, 20}; }

    void SplitSlotRanges() {
        constexpr auto kHalf = storages::redis::impl::kClusterHashSlots / 2;
        topology_infos_[0].slot_intervals = {{0, kHalf - 1}};
        topology_infos_[1].slot_intervals = {{kHalf, storages::redis::impl::kClusterHashSlots - 1}};
    }

    void UpdateTopologyWithConflictingRoles() {
        topology_infos_[1].slaves.push_back(topology_infos_[0].master);
        UpdateTopology();
        topology_infos_[1].slaves.pop_back();
    }

    void UpdateTopologyWithSharedReplica() {
        topology_infos_[0].slaves.push_back(topology_infos_[1].slaves.front());
        UpdateTopology();
        topology_infos_[0].slaves.pop_back();
    }

    void MoveSlotsToSecondShard() {
        topology_infos_[0].slot_intervals.clear();
        topology_infos_[1].slot_intervals = {{0, storages::redis::impl::kClusterHashSlots - 1}};
        UpdateTopology();
    }

    void RemoveFirstShard() {
        topology_infos_[1].slot_intervals = std::move(topology_infos_[0].slot_intervals);
        topology_infos_.erase(topology_infos_.begin());
    }

    void UpdateTopology(Clock::time_point timestamp = Clock::now() - std::chrono::minutes{1}) {
        storages::redis::impl::ClusterTopology topology(
            ++topology_version_,
            timestamp,
            topology_infos_,
            topology_threads_->GetRedisThreadPool(),
            topology_nodes_
        );
        {
            const auto previous = load_topology_.Read();
            topology.TrackSubscriptionSources(*previous, topology_nodes_);
        }
        load_topology_.Assign(std::move(topology));
    }

    std::size_t Recover() {
        return sentinel_thread_.RunInEvLoopSyncWithResult([this] { return storage_->RecoverSubscriptions(); });
    }

    void NotifyInstancesChanged(std::size_t shard) {
        sentinel_thread_.RunInEvLoopSyncWithResult([&] { storage_->RequestRecovery(shard); });
    }

    void Repair() {
        sentinel_thread_.RunInEvLoopSyncWithResult([this] { storage_->RepairMasterSubscriptions(); });
    }

    void WaitForShardedSubscribe() {
        ASSERT_TRUE(sharded_subscribe_.WaitForEventFor(utest::kMaxTestWaitTime));
        Flush();
    }

    void BalanceWithoutSamples() {
        storages::redis::impl::SubscriptionBalancingSettings settings;
        settings.strategy = storages::redis::impl::SubscriptionBalancingStrategy::kByCpuLoad;
        settings.metrics_level = storages::redis::impl::SubscriptionBalancingMetricsLevel::kOff;
        settings.load_poll_interval = std::chrono::hours{1};
        settings.rebalance_interval = std::chrono::hours{2};
        settings.load_max_age = std::chrono::hours{3};
        settings.migration_probability = 0;
        settings.max_migrations_per_cycle = 1;
        sentinel_thread_.RunInEvLoopSyncWithResult([&] { storage_->RebalanceByLoad({}, settings, balance_time_); });
    }

    void BalanceEmptyTopology() {
        InitStorage([this] { return load_topology_.Read(); });
        Subscribe("channel");
        ProcessCommands();
        sentinel_thread_.RunInEvLoopSyncWithResult([&] { storage_->RebalanceByLoad({}, {}, balance_time_); });
        Recover();
        Repair();
    }

    void BalanceByLoad(double min_load = 0) {
        using storages::redis::impl::SubscriptionBalancingSettings;
        using storages::redis::impl::SubscriptionBalancingStrategy;
        using storages::redis::impl::SubscriptionServerLoads;
        SubscriptionServerLoads loads{
            {server_ids_[0], {node_loads_[0], balance_time_}},
            {server_ids_[1], {node_loads_[1], balance_time_}},
            {server_ids_[2], {node_loads_[2], balance_time_}},
            {server_ids_[3], {node_loads_[3], balance_time_}}
        };
        SubscriptionBalancingSettings settings;
        settings.strategy = SubscriptionBalancingStrategy::kByNetLoad;
        settings.migration_probability = 1;
        settings.max_migrations_per_cycle = 1;
        settings.migration_limit_half_excess_percent = 0.001;
        settings.migration_probability_half_excess_percent = 0.001;
        settings.min_load = min_load;
        sentinel_thread_.RunInEvLoopSyncWithResult([&] { storage_->RebalanceByLoad(loads, settings, balance_time_); });
    }

    auto GetBalancingStatistics() { return storage_->GetStatistics().balancing; }

    void UseNearlyBalancedLoads() { node_loads_ = {103, 97, 103, 97}; }

    void Ssubscribe(
        const std::string& channel_name,
        storages::redis::CommandControl control = {},
        storages::redis::impl::Sentinel::UserMessageCallback callback =
            [](const auto&, const auto&) { return storages::redis::impl::Sentinel::Outcome::kOk; }
    ) {
        tokens_.push_back(storage_->Ssubscribe(channel_name, std::move(callback), control));
    }

    void ProcessCommands() { ProcessCommands(server_ids_[0], true); }

    void ProcessCommands(const storages::redis::ServerId& server_id, bool success) {
        for (auto& cmd : TakePendingCommands()) {
            ProcessCommand(std::move(cmd), server_id, success);
        }
        Flush();
    }

    void ProcessCommand(
        storages::redis::impl::CommandPtr cmd,
        const storages::redis::ServerId& server_id,
        bool success
    ) {
        const auto& [command, channel] = cmd->args.GetCommandAndChannel();
        storages::redis::ReplyPtr reply;
        if (success) {
            storages::redis::ReplyData reply_data(storages::redis::ReplyData::Array{
                storages::redis::ReplyData(command),
                storages::redis::ReplyData(channel),
                storages::redis::ReplyData(1)
            });
            reply = std::make_shared<storages::redis::Reply>(command, std::move(reply_data));
        } else {
            reply = std::make_shared<storages::redis::Reply>(
                command,
                storages::redis::ReplyData::CreateError("network unavailable"),
                storages::redis::ReplyStatus::kEndOfFileError
            );
        }
        reply->server_id = server_id;
        cmd->callback({}, reply);
    }

    void ProcessShardedUnsubscribe(
        const storages::redis::impl::CommandPtr& subscribe,
        const storages::redis::ServerId& server_id
    ) {
        const auto channel = subscribe->args.GetCommandAndChannel().channel;
        auto reply = std::make_shared<storages::redis::Reply>(
            "SUNSUBSCRIBE",
            storages::redis::ReplyData::Array{
                storages::redis::ReplyData("sunsubscribe"),
                storages::redis::ReplyData(channel),
                storages::redis::ReplyData(0)
            }
        );
        reply->server_id = server_id;
        subscribe->callback({}, std::move(reply));
    }

    void PublishSharded(
        const storages::redis::impl::CommandPtr& subscription,
        std::size_t node,
        const std::string& message
    ) {
        using storages::redis::ReplyData;
        const auto channel = subscription->args.GetCommandAndChannel().channel;
        auto reply = std::make_shared<
            storages::redis::Reply>("SSUBSCRIBE", ReplyData::Array{{"smessage"}, {channel}, message});
        reply->server_id = server_ids_.at(node);
        subscription->callback(subscription, std::move(reply));
        Flush();
    }

    std::vector<storages::redis::impl::CommandPtr> TakePendingCommands() {
        sharded_subscribe_.Reset();
        return std::exchange(cmds_, {});
    }

    void SetGroupCommandControl(const storages::redis::CommandControl& control) {
        storage_->SetCommandControl(control);
    }

    void Rebalance(size_t shard) { storage_->DoRebalance(shard, weights_); }

    void Rebalance(size_t shard, storages::redis::impl::SubscriptionStorageBase::ServerWeights weights) {
        storage_->DoRebalance(shard, std::move(weights));
    }

    void Flush() { static_cast<void>(storage_->GetStatistics()); }

    void UnsubscribeFirst() { tokens_.front().Unsubscribe(); }

    void ResetTokens() { tokens_.clear(); }

    const auto& GetSubscriptionsByHost() const { return subscriptions_by_host_; }

    const auto& GetShardedSubscriptionsByHost() const { return ssubscriptions_by_host_; }

    const auto& GetSunsubscribedChannels() const { return sunsubscribed_channels_; }

    const auto& GetPendingCommands() const { return cmds_; }

    const auto& GetServerId(std::size_t index) const { return server_ids_.at(index); }

    storages::redis::ServerId GetSubscriptionServerId(const std::string& channel) {
        const auto statistics = storage_->GetStatistics();
        return *statistics.by_shard.front().by_channel.at(channel).server_id;
    }

private:
    engine::ev::ThreadPool thread_pool_{engine::ev::ThreadPoolConfig{1, "redis_subscription_test"}};
    engine::ev::ThreadControl sentinel_thread_{thread_pool_.NextThread()};
    std::vector<storages::redis::ServerId> server_ids_ = std::vector{
        MakeServerId("host0"),
        MakeServerId("host1"),
        MakeServerId("host2"),
        MakeServerId("host3"),
        MakeServerId("host4"),
        MakeServerId("host5"),
    };

    /// Which hosts do we have
    const storages::redis::impl::ClusterSubscriptionStorage::ServerWeights weights_ = {
        {server_ids_[0], 1},
        {server_ids_[1], 1},
        {server_ids_[2], 1},
        {server_ids_[3], 1},
        {server_ids_[4], 1},
        {server_ids_[5], 1},

    };

    const size_t kShardsCount_ = 3;
    std::unique_ptr<Storage> storage_;
    std::unordered_map<std::string, size_t> subscriptions_by_host_;
    std::unordered_map<std::string, size_t> ssubscriptions_by_host_;
    std::vector<std::string> sunsubscribed_channels_;
    std::vector<storages::redis::impl::SubscriptionToken> tokens_;
    std::vector<storages::redis::impl::CommandPtr> cmds_;
    engine::SingleConsumerEvent sharded_subscribe_;
    static constexpr std::size_t kLoadNodeCount = 4;
    std::size_t topology_version_{0};
    std::array<double, kLoadNodeCount> node_loads_{80, 20, 80, 20};
    storages::redis::impl::Statistics node_statistics_;
    std::shared_ptr<storages::redis::impl::ThreadPools> topology_threads_;
    std::vector<std::unique_ptr<MockRedisServer>> topology_servers_;
    storages::redis::impl::NodesStorage topology_nodes_;
    rcu::Variable<storages::redis::impl::ClusterTopology, rcu::ExclusiveRcuTraits> load_topology_;
    std::shared_ptr<storages::redis::impl::RedisConnectionHolder> second_shard_master_;
    storages::redis::impl::ClusterShardHostInfos topology_infos_;
};

/// A separate fixture class: gtest forbids mixing TEST_F and UTEST_F in one test suite
class SubscriptionCancellationTest : public SubscriptionTest {};

UTEST(ClusterSubscriptionStorage, CoalescesNodeChangesAndCancelsRecoveryOnStop) {
    using namespace storages::redis::impl;
    engine::ev::ThreadPool threads{engine::ev::ThreadPoolConfig{1, "redis_recovery_test"}};
    auto control = threads.NextThread();
    rcu::Variable<ClusterTopology, rcu::ExclusiveRcuTraits> topology;
    engine::SingleConsumerEvent recovered;
    int recoveries = 0;
    ClusterSubscriptionStorage storage{
        control,
        2,
        [&] {
            ++recoveries;
            recovered.Send();
            return topology.Read();
        }
    };
    control.RunInEvLoopSyncWithResult([&] {
        storage.RequestRecovery(0);
        storage.RequestRecovery(1);
        EXPECT_EQ(recoveries, 0);
    });
    ASSERT_TRUE(recovered.WaitForEventFor(utest::kMaxTestWaitTime));
    control.RunInEvLoopSyncWithResult([&] {
        EXPECT_EQ(recoveries, 1);
        storage.RequestRecovery(1);
        storage.Stop();
    });
    control.RunInEvLoopSyncWithResult([&] { EXPECT_EQ(recoveries, 1); });
}

}  // namespace

UTEST_F(SubscriptionTest, Base) {
    const std::unordered_map<std::string, size_t> expected = {
        /// {"host0", 1}, - no need to resubscribe host0  because it should be
        /// already have enough subscriptions.
        /// Initial subscription done to host0 (see cmds processing)
        {"host1", 1},
        {"host2", 1},
        {"host3", 1},
        {"host4", 1},
        {"host5", 1},
    };

    Subscribe("channel0");
    Subscribe("channel1");
    Subscribe("channel2");
    Subscribe("channel3");
    Subscribe("channel4");
    Subscribe("channel5");

    ProcessCommands();
    Rebalance(0);

    const auto& subscriptions_by_host = GetSubscriptionsByHost();

    /// Check balance
    EXPECT_EQ(5ull, subscriptions_by_host.size());
    EXPECT_EQ(expected, subscriptions_by_host);
}

/// Test subscriptions are evenly distributed between connections
UTEST_F(SubscriptionTest, Sharded) {
    const std::unordered_map<std::string, size_t> expected = {
        /// {"host0", 1}, - no need to resubscribe host0  because it should be
        /// already have enough subscriptions.
        /// Initial subscription done to host0 (see ProcessCommands())
        {"host1", 1},
        {"host2", 1},
        {"host3", 1},
        {"host4", 1},
        {"host5", 1},
    };

    Ssubscribe("channel0");
    Ssubscribe("channel1");
    Ssubscribe("channel2");
    Ssubscribe("channel3");
    Ssubscribe("channel4");
    Ssubscribe("channel5");

    ProcessCommands();
    Rebalance(0);

    const auto& subscriptions_by_host = GetShardedSubscriptionsByHost();

    /// Check balance
    EXPECT_EQ(5ull, subscriptions_by_host.size());
    EXPECT_EQ(expected, subscriptions_by_host);
}

/// Tokens are released while the task is cancelled: SUNSUBSCRIBE must still be sent
/// instead of throwing out of ~SubscriptionToken()
UTEST_F(SubscriptionCancellationTest, ShardedUnsubscribe) {
    Ssubscribe("channel0");
    ProcessCommands();

    engine::current_task::RequestCancel();
    ResetTokens();

    EXPECT_EQ(GetSunsubscribedChannels(), std::vector<std::string>{"channel0"});
}

/// The same for an expired inherited deadline, which drops the command instead of throwing
UTEST_F(SubscriptionCancellationTest, ShardedUnsubscribeWithExpiredDeadline) {
    Ssubscribe("channel0");
    ProcessCommands();

    server::request::kTaskInheritedData.Set({
        .path = {},
        .method = {},
        .start_time = {},
        .deadline = engine::Deadline::Passed(),
    });
    ResetTokens();

    EXPECT_EQ(GetSunsubscribedChannels(), std::vector<std::string>{"channel0"});
}

UTEST_F(SubscriptionTest, FailedRecoveryRetriesAnyServer) {
    Subscribe("channel");
    ProcessCommands();

    const auto& target_server = GetServerId(1);
    Rebalance(0, {{target_server, 1}});
    ASSERT_EQ(GetPendingCommands().size(), 1);
    ASSERT_TRUE(GetPendingCommands().front()->control.force_server_id);
    EXPECT_EQ(*GetPendingCommands().front()->control.force_server_id, target_server);

    ProcessCommands(target_server, false);
    ASSERT_EQ(GetPendingCommands().size(), 1);
    ASSERT_TRUE(GetPendingCommands().front()->control.force_server_id);
    EXPECT_TRUE(GetPendingCommands().front()->control.force_server_id->IsAny());

    ProcessCommands(target_server, true);
    EXPECT_TRUE(GetPendingCommands().empty());
}

UTEST_F(SubscriptionTest, EmptyTopologyDoesNotMoveSubscriptions) {
    BalanceEmptyTopology();
    EXPECT_TRUE(GetPendingCommands().empty());
}

UTEST_F(SubscriptionTest, LoadBalanceHashTagsUseExistingSlotMapping) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    SplitSlotRanges();
    UpdateTopology();
    constexpr auto kHalf = storages::redis::impl::kClusterHashSlots / 2;
    const auto master_index = storages::redis::impl::HashSlot("channel{same}one") < kHalf ? 0 : 2;
    Ssubscribe("channel{same}one");
    Ssubscribe("channel{same}two");
    ProcessCommands(GetServerId(master_index), true);
    for (int cycle = 0; cycle < 2; ++cycle) {
        BalanceByLoad();
        ASSERT_EQ(GetPendingCommands().size(), 1);
        EXPECT_EQ(GetPendingCommands().front()->args.GetCommandAndChannel().command, "SSUBSCRIBE");
        const auto target = *GetPendingCommands().front()->control.force_server_id;
        EXPECT_EQ(target, GetServerId(master_index + 1));
        ProcessCommands(target, true);
    }
}

UTEST_F(SubscriptionTest, ChannelAndPatternCanMoveAcrossShards) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    UseColdSecondShard();
    Subscribe("channel");
    Psubscribe("channel*");
    ProcessCommands();

    std::vector<std::string> commands;
    for (int cycle = 0; cycle < 2; ++cycle) {
        BalanceByLoad();
        ASSERT_EQ(GetPendingCommands().size(), 1);
        const auto& cmd = GetPendingCommands().front();
        commands.emplace_back(cmd->args.GetCommandAndChannel().command);
        const auto target = *cmd->control.force_server_id;
        EXPECT_TRUE(target == GetServerId(2) || target == GetServerId(3));
        ProcessCommands(target, true);
    }
    EXPECT_THAT(commands, testing::UnorderedElementsAre("SUBSCRIBE", "PSUBSCRIBE"));
    EXPECT_EQ(GetBalancingStatistics()->completed, 2);
}

UTEST_F(SubscriptionTest, LoadBalanceRejectsAckFromDisconnectedTarget) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology({.enable_second_shard_subscriptions = false}));
    Subscribe("channel");
    ProcessCommands();
    BalanceByLoad();
    auto target = TakePendingCommands();
    ASSERT_EQ(target.size(), 1);
    ASSERT_EQ(target.front()->control.force_server_id, GetServerId(1));

    // The target socket closed while its ACK was queued on the sentinel thread.
    ASSERT_NO_FATAL_FAILURE(DisconnectLoadNode(1));
    ProcessCommand(target.front(), GetServerId(1), true);
    Flush();
    EXPECT_EQ(GetSubscriptionServerId("channel"), GetServerId(0));
    EXPECT_FALSE(GetSubscriptionsByHost().contains(GetServerId(0).GetDescription()));
    ProcessCommand(target.front(), GetServerId(1), false);
    Flush();
    EXPECT_TRUE(GetPendingCommands().empty());
    const auto stats = GetBalancingStatistics();
    ASSERT_TRUE(stats);
    EXPECT_EQ(stats->completed, 0);
    EXPECT_EQ(stats->errors, 1);
}

UTEST_F(SubscriptionTest, LoadMovesWaitForTopologyToStabilize) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    Ssubscribe("channel{tag}");
    ProcessCommands();

    const auto interval = storages::redis::impl::SubscriptionBalancingSettings{}.rebalance_interval;
    UpdateTopology(balance_time_ - interval + std::chrono::milliseconds{1});
    BalanceByLoad();
    EXPECT_TRUE(GetPendingCommands().empty());

    UpdateTopology(balance_time_ - interval);
    BalanceByLoad();
    ASSERT_EQ(GetPendingCommands().size(), 1);
    EXPECT_EQ(GetPendingCommands().front()->control.force_server_id, GetServerId(1));
}

UTEST_F(SubscriptionTest, AmbiguousTopologyPausesNewLoadMovesAndMasterRepairs) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    SplitSlotRanges();
    UpdateTopology();
    Subscribe("regular");
    Subscribe("master", MasterOnly());
    ProcessCommands();

    PromoteReplica(0);
    UpdateTopologyWithSharedReplica();
    BalanceByLoad();
    Repair();
    EXPECT_TRUE(GetPendingCommands().empty());
    EXPECT_EQ(GetBalancingStatistics()->attempts, 0);

    UpdateTopology();
    BalanceByLoad();
    Repair();
    auto moves = TakePendingCommands();
    ASSERT_EQ(moves.size(), 2);
    EXPECT_EQ(GetBalancingStatistics()->attempts, 1);

    // Both destinations are still eligible when the replies arrive.
    UpdateTopologyWithSharedReplica();
    for (const auto& move : moves) {
        ProcessCommand(move, *move->control.force_server_id, true);
    }
    Flush();
    EXPECT_EQ(GetSubscriptionServerId("master"), GetServerId(1));
    EXPECT_EQ(GetBalancingStatistics()->completed, 1);
}

UTEST_F(SubscriptionTest, SlotMoveWaitsForAutomaticUnsubscribe) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    Ssubscribe("channel");
    const auto source = GetPendingCommands().at(0);
    ProcessCommands();

    SplitSlotRanges();
    UpdateTopology(Clock::now());
    Recover();
    ASSERT_TRUE(GetPendingCommands().empty());
    SetGroupCommandControl(MasterOnly());
    Repair();
    ASSERT_TRUE(GetPendingCommands().empty());

    ProcessShardedUnsubscribe(source, GetServerId(0));
    Flush();
    ASSERT_EQ(GetPendingCommands().size(), 1);
    EXPECT_TRUE(GetPendingCommands().front()->control.force_server_id->IsAny());
    ProcessCommands(GetServerId(2), true);
    EXPECT_TRUE(GetSunsubscribedChannels().empty());
    EXPECT_EQ(GetSubscriptionServerId("channel"), GetServerId(2));
}

UTEST_F(SubscriptionTest, ShardedRecoveryUsesNewSlotOwnerAfterTopologyStabilizes) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    Ssubscribe("channel{tag}");
    ProcessCommands();
    MoveSlotsToSecondShard();
    // Even on a stable topology, a source outside the slot's pool is not a load candidate.
    BalanceByLoad();
    EXPECT_TRUE(GetPendingCommands().empty());

    Recover();
    ASSERT_EQ(GetPendingCommands().size(), 1);
    const auto target = *GetPendingCommands().front()->control.force_server_id;
    EXPECT_TRUE(target == GetServerId(2) || target == GetServerId(3));
    EXPECT_TRUE(GetSunsubscribedChannels().empty());
    ProcessCommands(target, true);
    EXPECT_EQ(GetSunsubscribedChannels(), std::vector<std::string>{"channel{tag}"});
    const auto stats = GetBalancingStatistics();
    ASSERT_TRUE(stats);
    EXPECT_EQ(stats->attempts, 0);
    EXPECT_EQ(stats->completed, 0);
    EXPECT_EQ(stats->errors, 0);
}

UTEST_F(SubscriptionTest, SlotRollbackReusesTheRetainedSubscription) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    Ssubscribe("test");
    ProcessCommands();

    MoveSlotsToSecondShard();
    Recover();
    const auto pending = TakePendingCommands();
    ASSERT_EQ(pending.size(), 1);
    const auto target = *pending.front()->control.force_server_id;
    SplitSlotRanges();
    UpdateTopology();
    Recover();
    ProcessCommand(pending.front(), target, true);
    Flush();
    EXPECT_EQ(GetSunsubscribedChannels(), std::vector<std::string>{"test"});
    EXPECT_EQ(GetShardedSubscriptionsByHost().at(target.GetDescription()), 0);

    ProcessShardedUnsubscribe(pending.front(), target);
    Flush();
    EXPECT_TRUE(GetPendingCommands().empty());
    EXPECT_EQ(GetSubscriptionServerId("test"), GetServerId(0));
}

UTEST_F(SubscriptionTest, SlotRecoveryWaitsForConsistentTopology) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    ASSERT_GE(storages::redis::impl::HashSlot("channel"), storages::redis::impl::kClusterHashSlots / 2);
    Ssubscribe("channel");
    ProcessCommands(GetServerId(1), true);

    SplitSlotRanges();
    UpdateTopologyWithConflictingRoles();
    Recover();
    EXPECT_TRUE(GetPendingCommands().empty());
    EXPECT_TRUE(GetSunsubscribedChannels().empty());

    UpdateTopology();
    Recover();
    ASSERT_EQ(GetPendingCommands().size(), 1);
    const auto target = *GetPendingCommands().front()->control.force_server_id;
    EXPECT_TRUE(target == GetServerId(2) || target == GetServerId(3));
    ProcessCommands(target, true);
    EXPECT_EQ(GetSubscriptionServerId("channel"), target);
}

UTEST_F(SubscriptionTest, RecoveryVisitsOnlyAffectedSubscriptions) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    Ssubscribe("first");
    Ssubscribe("second");
    Subscribe("global");
    ProcessCommands();
    EXPECT_EQ(Recover(), 3);
    EXPECT_TRUE(GetPendingCommands().empty());
    EXPECT_EQ(Recover(), 0);

    ASSERT_NO_FATAL_FAILURE(DisconnectLoadNode(3));
    EXPECT_EQ(Recover(), 1);
    EXPECT_EQ(Recover(), 0);

    Ssubscribe("third");
    ProcessCommands();
    ASSERT_NO_FATAL_FAILURE(DisconnectLoadNode(1));
    EXPECT_EQ(Recover(), 4);
    EXPECT_TRUE(GetPendingCommands().empty());
}

UTEST_F(SubscriptionTest, OnlyRepairFollowsPromotedMaster) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    Ssubscribe("channel{tag}", MasterOnly());
    ProcessCommands();
    PromoteReplica(0);
    UpdateTopology(Clock::now());
    BalanceByLoad();
    Recover();
    EXPECT_TRUE(GetPendingCommands().empty());

    Repair();
    Repair();
    ASSERT_EQ(GetPendingCommands().size(), 1);
    EXPECT_EQ(GetPendingCommands().front()->control.force_server_id, GetServerId(1));
    EXPECT_TRUE(GetSunsubscribedChannels().empty());
    ProcessCommands(GetServerId(1), true);
    EXPECT_EQ(GetSunsubscribedChannels(), std::vector<std::string>{"channel{tag}"});
    EXPECT_EQ(GetSubscriptionServerId("channel{tag}"), GetServerId(1));
    EXPECT_EQ(GetBalancingStatistics()->attempts, 0);
    EXPECT_EQ(GetBalancingStatistics()->completed, 0);
}

UTEST_F(SubscriptionTest, MasterRepairDoesNotWaitForMissingSourceAfterFailover) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology({.recovery = {.slot_recovery_delay = std::chrono::hours{1}}}));
    Ssubscribe("test", MasterOnly());
    Ssubscribe("channel", MasterOnly());
    ProcessCommands();

    // The slot range is unchanged and the old connection is still open.
    PromoteReplicaWithoutOldMaster();
    Recover();
    ASSERT_TRUE(GetPendingCommands().empty());

    // Before the next tick, the slot for "channel" moves to the second shard. "test" stays on the first.
    SplitSlotRanges();
    UpdateTopology(Clock::now());
    Repair();
    ASSERT_EQ(GetPendingCommands().size(), 1);
    EXPECT_EQ(GetPendingCommands().front()->args.GetCommandAndChannel().channel, "test");
    EXPECT_EQ(GetPendingCommands().front()->control.force_server_id, GetServerId(1));
    EXPECT_TRUE(GetSunsubscribedChannels().empty());
    ProcessCommands(GetServerId(1), true);
    EXPECT_EQ(GetSubscriptionServerId("test"), GetServerId(1));
    EXPECT_EQ(GetSubscriptionServerId("channel"), GetServerId(0));
    EXPECT_EQ(GetSunsubscribedChannels(), std::vector<std::string>{"test"});
}

UTEST_F(SubscriptionTest, MasterRepairWaitsForAutomaticUnsubscribeAfterShardRemoval) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    Ssubscribe("channel", MasterOnly());
    const auto source = GetPendingCommands().at(0);
    ProcessCommands();

    // The remaining shard takes all slots and reuses the old shard's index.
    RemoveFirstShard();
    UpdateTopology(Clock::now());
    Repair();
    Recover();
    Repair();
    ASSERT_TRUE(GetPendingCommands().empty());

    ProcessShardedUnsubscribe(source, GetServerId(0));
    Flush();
    ASSERT_EQ(GetPendingCommands().size(), 1);
    ProcessCommands(GetServerId(2), true);
    EXPECT_EQ(GetSubscriptionServerId("channel"), GetServerId(2));
    EXPECT_TRUE(GetSunsubscribedChannels().empty());
}

UTEST_F(SubscriptionTest, SlotRecoveryDropsRemovedChannelsFromIndex) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    Ssubscribe("removed");
    const auto source = GetPendingCommands().at(0);
    ProcessCommands();
    EXPECT_EQ(Recover(), 1);
    UnsubscribeFirst();
    ProcessShardedUnsubscribe(source, GetServerId(0));
    Flush();

    // The total number of entries is unchanged, but only the new channel can move.
    Ssubscribe("replacement");
    ProcessCommands();
    ASSERT_NO_FATAL_FAILURE(DisconnectLoadNode(0));
    EXPECT_EQ(Recover(), 1);
    ASSERT_EQ(GetPendingCommands().size(), 1);
    EXPECT_EQ(GetPendingCommands().front()->args.GetCommandAndChannel().channel, "replacement");
    EXPECT_EQ(GetPendingCommands().front()->control.force_server_id, GetServerId(1));
}

UTEST_F(SubscriptionTest, OnlyShardedSubscriptionsFollowSlotRemovalBeforeMasterRepair) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    Subscribe("channel", MasterOnly());
    Ssubscribe("sharded{tag}", MasterOnly());
    ProcessCommands();

    // The old master is still connected after its last slot moves.
    RemoveFirstShard();
    UpdateTopology();
    Recover();
    ASSERT_EQ(GetPendingCommands().size(), 1);
    EXPECT_EQ(GetPendingCommands().front()->args.GetCommandAndChannel().channel, "sharded{tag}");
    Repair();
    ASSERT_EQ(GetPendingCommands().size(), 2);
    for (const auto& command : GetPendingCommands()) {
        EXPECT_EQ(command->control.force_server_id, GetServerId(2));
    }
    EXPECT_TRUE(GetSunsubscribedChannels().empty());
    ProcessCommands(GetServerId(2), true);
    EXPECT_EQ(GetSubscriptionServerId("channel"), GetServerId(2));
    EXPECT_EQ(GetSubscriptionServerId("sharded{tag}"), GetServerId(2));
    EXPECT_EQ(GetSunsubscribedChannels(), std::vector<std::string>{"sharded{tag}"});
}

UTEST_F(SubscriptionTest, SlotRecoveryRetriesOnAvailabilityAndBacksOffOnError) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology({.enable_second_shard_subscriptions = false}));
    Ssubscribe("channel{tag}");
    ProcessCommands(GetServerId(1), true);
    MoveSlotsToSecondShard();
    SetGroupCommandControl(MasterOnly());
    Recover();
    Repair();
    EXPECT_TRUE(GetPendingCommands().empty());
    ASSERT_NO_FATAL_FAILURE(ConnectSecondShardMaster());
    NotifyInstancesChanged(1);
    ASSERT_NO_FATAL_FAILURE(WaitForShardedSubscribe());
    ASSERT_EQ(GetPendingCommands().size(), 1);
    EXPECT_EQ(GetPendingCommands().front()->control.force_request_to_master, true);
    BalanceWithoutSamples();
    Repair();
    ASSERT_EQ(GetPendingCommands().size(), 1);
    EXPECT_EQ(GetPendingCommands().front()->control.force_server_id, GetServerId(2));
    ProcessCommands(GetServerId(2), false);
    Recover();
    EXPECT_TRUE(GetSunsubscribedChannels().empty());
    EXPECT_TRUE(GetPendingCommands().empty());
    EXPECT_EQ(GetSubscriptionServerId("channel{tag}"), GetServerId(1));
    Repair();
    ASSERT_EQ(GetPendingCommands().size(), 1);
    EXPECT_EQ(GetPendingCommands().front()->control.force_server_id, GetServerId(2));
    EXPECT_EQ(GetBalancingStatistics()->errors, 0);
}

UTEST_F(SubscriptionTest, SlotHandoverDeliversFromBothMastersOnlyDuringOverlap) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    std::vector<std::string> messages;
    Ssubscribe("channel", MasterOnly(), [&](const auto&, const auto& message) {
        messages.push_back(message);
        return storages::redis::impl::Sentinel::Outcome::kOk;
    });
    const auto source = GetPendingCommands().at(0);
    ProcessCommands();
    PublishSharded(source, 0, "1");
    MoveSlotsToSecondShard();
    Recover();
    ASSERT_EQ(GetPendingCommands().size(), 1);
    const auto target = GetPendingCommands().front();
    EXPECT_TRUE(GetSunsubscribedChannels().empty());
    PublishSharded(source, 0, "2");
    ProcessCommands(GetServerId(2), true);
    ASSERT_EQ(GetSunsubscribedChannels().size(), 1);
    PublishSharded(source, 0, "3");
    PublishSharded(target, 2, "3");
    ProcessShardedUnsubscribe(source, GetServerId(0));
    PublishSharded(target, 2, "4");
    EXPECT_THAT(messages, ::testing::ElementsAre("1", "2", "3", "3", "4"));
    EXPECT_EQ(GetSubscriptionServerId("channel"), GetServerId(2));
    ResetTokens();
}

UTEST_F(SubscriptionTest, RepairDiscardsAckFromDemotedMaster) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    UseTwoReplicas();
    Ssubscribe("channel{tag}");
    ProcessCommands();
    SetGroupCommandControl(MasterOnly());
    PromoteReplica(0);
    UpdateTopology();
    Repair();
    auto pending = TakePendingCommands();
    ASSERT_EQ(pending.size(), 1);
    PromoteReplica(1);
    UpdateTopology();
    ProcessCommand(pending.front(), GetServerId(1), true);
    Flush();
    EXPECT_EQ(GetSubscriptionServerId("channel{tag}"), GetServerId(0));
    EXPECT_EQ(GetShardedSubscriptionsByHost().at(GetServerId(1).GetDescription()), 0);
    ProcessShardedUnsubscribe(pending.front(), GetServerId(1));
    Flush();
    EXPECT_TRUE(GetPendingCommands().empty());
    Repair();
    ASSERT_EQ(GetPendingCommands().size(), 1);
    EXPECT_EQ(GetPendingCommands().front()->control.force_server_id, GetServerId(3));
}

UTEST_F(SubscriptionTest, RepairRunsIndependentlyOfLoadScheduleAndBudget) {
    EXPECT_EQ(LoadTopologySettings{}.recovery.master_repair_interval, std::chrono::seconds{30});
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology({.recovery = {.master_repair_interval = std::chrono::milliseconds{10}}}));
    UpdateTopology(balance_time_ - std::chrono::hours{3});
    Subscribe("channel");
    Psubscribe("pattern*");
    Ssubscribe("sharded");
    ProcessCommands(GetServerId(1), true);
    BalanceWithoutSamples();
    EXPECT_TRUE(GetPendingCommands().empty());
    SetGroupCommandControl(MasterOnly());
    ASSERT_NO_FATAL_FAILURE(WaitForShardedSubscribe());
    EXPECT_EQ(GetPendingCommands().size(), 3);

    // Failed repairs must retry on the next timer tick even without another load sample.
    ProcessCommands(GetServerId(0), false);
    ASSERT_NO_FATAL_FAILURE(WaitForShardedSubscribe());
    EXPECT_EQ(GetPendingCommands().size(), 3);
    EXPECT_EQ(GetBalancingStatistics()->attempts, 0);
    EXPECT_EQ(GetBalancingStatistics()->active_pools, 0);
}

UTEST_F(SubscriptionTest, RepairUsesAnyClusterMasterWithoutMovingBetweenMasters) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    Subscribe("on-master");
    ProcessCommands(GetServerId(2), true);
    Subscribe("on-replica");
    Psubscribe("pattern*");
    ProcessCommands(GetServerId(1), true);
    SetGroupCommandControl(MasterOnly());
    ASSERT_NO_FATAL_FAILURE(DisconnectLoadNode(0));
    Repair();
    ASSERT_EQ(GetPendingCommands().size(), 2);
    for (const auto& command : GetPendingCommands()) {
        EXPECT_NE(command->args.GetCommandAndChannel().channel, "on-master");
        EXPECT_EQ(command->control.force_server_id, GetServerId(2));
    }
    ProcessCommands(GetServerId(2), true);
    EXPECT_EQ(GetSubscriptionServerId("pattern*"), GetServerId(2));
    EXPECT_EQ(GetSubscriptionServerId("on-replica"), GetServerId(2));
    EXPECT_EQ(GetBalancingStatistics()->attempts, 0);
}

UTEST_F(SubscriptionTest, RepairKeepsSourcePromotedBeforeOtherMasterReplies) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    Subscribe("channel");
    ProcessCommands(GetServerId(1), true);
    SetGroupCommandControl(MasterOnly());
    ASSERT_NO_FATAL_FAILURE(DisconnectLoadNode(0));
    Repair();
    ASSERT_EQ(GetPendingCommands().size(), 1);
    EXPECT_EQ(GetPendingCommands().front()->control.force_server_id, GetServerId(2));

    PromoteReplica(0);
    UpdateTopology();
    ProcessCommands(GetServerId(2), true);
    EXPECT_EQ(GetSubscriptionServerId("channel"), GetServerId(1));
    EXPECT_EQ(GetSubscriptionsByHost().at(GetServerId(2).GetDescription()), 0);
}

UTEST_F(SubscriptionTest, RepairUsesFirstRemainingSubscriberAndDropsObsoleteAck) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    SetGroupCommandControl(MasterOnly());
    storages::redis::CommandControl allow_replica;
    allow_replica.force_request_to_master = false;
    Ssubscribe("channel", allow_replica);
    Ssubscribe("channel");
    ProcessCommands(GetServerId(1), true);
    Repair();
    EXPECT_TRUE(GetPendingCommands().empty());

    UnsubscribeFirst();
    Repair();
    ASSERT_EQ(GetPendingCommands().size(), 1);
    EXPECT_EQ(GetPendingCommands().front()->control.force_request_to_master, true);
    SetGroupCommandControl({});
    ProcessCommands(GetServerId(0), true);
    EXPECT_EQ(GetSubscriptionServerId("channel"), GetServerId(1));
    EXPECT_EQ(GetShardedSubscriptionsByHost().at(GetServerId(0).GetDescription()), 0);
    EXPECT_EQ(GetBalancingStatistics()->errors, 0);
}

UTEST_F(SubscriptionTest, UnexpectedRepairAckKeepsSourceAndAllowsRetry) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    Ssubscribe("channel");
    ProcessCommands(GetServerId(1), true);
    SetGroupCommandControl(MasterOnly());
    Repair();
    auto pending = TakePendingCommands();
    ASSERT_EQ(pending.size(), 1);
    ProcessCommand(pending.front(), GetServerId(2), true);
    Flush();
    EXPECT_EQ(GetSubscriptionServerId("channel"), GetServerId(1));
    ProcessShardedUnsubscribe(pending.front(), GetServerId(2));
    Flush();
    Repair();
    ASSERT_EQ(GetPendingCommands().size(), 1);
    EXPECT_EQ(GetPendingCommands().front()->control.force_server_id, GetServerId(0));
}

UTEST_F(SubscriptionTest, LiftingMasterRequirementAllowsSlotRecoveryOnReplica) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    SetGroupCommandControl(MasterOnly());
    Ssubscribe("channel{tag}");
    ProcessCommands();
    ASSERT_NO_FATAL_FAILURE(DisconnectLoadNode(2));
    MoveSlotsToSecondShard();
    Recover();
    ASSERT_TRUE(GetPendingCommands().empty());
    SetGroupCommandControl({});
    ASSERT_NO_FATAL_FAILURE(WaitForShardedSubscribe());
    ASSERT_EQ(GetPendingCommands().size(), 1);
    EXPECT_EQ(GetPendingCommands().front()->control.force_server_id, GetServerId(3));
}

UTEST_F(SubscriptionTest, NextSubscriberCanRecoverAfterSlotMoved) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    Ssubscribe("channel", MasterOnly());
    Ssubscribe("channel");
    ProcessCommands();

    ASSERT_NO_FATAL_FAILURE(DisconnectLoadNode(2));
    MoveSlotsToSecondShard();
    Recover();
    EXPECT_TRUE(GetPendingCommands().empty());
    UnsubscribeFirst();
    ASSERT_NO_FATAL_FAILURE(WaitForShardedSubscribe());
    ASSERT_EQ(GetPendingCommands().size(), 1);
    EXPECT_EQ(GetPendingCommands().front()->control.force_server_id, GetServerId(3));
    EXPECT_EQ(GetBalancingStatistics()->attempts, 0);
}

UTEST_F(SubscriptionTest, NextSubscriberOnlyRechecksItsOwnChannel) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    Ssubscribe("channel", MasterOnly());
    Ssubscribe("channel");
    Ssubscribe("unrelated", MasterOnly());
    ProcessCommands();

    MoveSlotsToSecondShard();
    Recover();
    ASSERT_EQ(GetPendingCommands().size(), 2);
    ProcessCommands(GetServerId(2), false);
    ASSERT_TRUE(GetPendingCommands().empty());

    // The failed move for the unrelated channel must wait for the next master check.
    UnsubscribeFirst();
    ASSERT_NO_FATAL_FAILURE(WaitForShardedSubscribe());
    ASSERT_EQ(GetPendingCommands().size(), 1);
    EXPECT_EQ(GetPendingCommands().front()->args.GetCommandAndChannel().channel, "channel");
}

class ReplicaMigrationTest : public SubscriptionTest {
protected:
    void StartReplicaMigration() {
        ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
        Ssubscribe("channel{tag}");
        ASSERT_EQ(GetPendingCommands().size(), 1);
        source_ = GetPendingCommands().front();
        ProcessCommands();

        BalanceByLoad();
        auto pending = TakePendingCommands();
        ASSERT_EQ(pending.size(), 1);
        replica_ = std::move(pending.front());
        ASSERT_EQ(replica_->control.force_server_id, GetServerId(1));
    }

    storages::redis::impl::CommandPtr source_;
    storages::redis::impl::CommandPtr replica_;
};

UTEST_F(ReplicaMigrationTest, RecoversSlotMovedWhileWaitingForUnsubscribe) {
    ASSERT_NO_FATAL_FAILURE(StartReplicaMigration());
    ProcessCommand(replica_, GetServerId(1), true);
    Flush();
    ASSERT_EQ(GetSunsubscribedChannels().size(), 1);

    MoveSlotsToSecondShard();
    Recover();
    EXPECT_TRUE(GetPendingCommands().empty());

    // No further topology events or load samples arrive after the old subscription is gone.
    ProcessShardedUnsubscribe(source_, GetServerId(0));
    ASSERT_NO_FATAL_FAILURE(WaitForShardedSubscribe());
    ASSERT_EQ(GetPendingCommands().size(), 1);
    const auto target = *GetPendingCommands().front()->control.force_server_id;
    EXPECT_TRUE(target == GetServerId(2) || target == GetServerId(3));
    EXPECT_EQ(GetBalancingStatistics()->attempts, 1);
}

UTEST_F(ReplicaMigrationTest, RechecksSlotAndMasterRequirementAfterUnsubscribe) {
    ASSERT_NO_FATAL_FAILURE(StartReplicaMigration());
    ProcessCommand(replica_, GetServerId(1), true);
    Flush();
    ASSERT_EQ(GetSunsubscribedChannels().size(), 1);

    SetGroupCommandControl(MasterOnly());
    MoveSlotsToSecondShard();
    Recover();
    EXPECT_TRUE(GetPendingCommands().empty());
    ProcessShardedUnsubscribe(source_, GetServerId(0));
    ASSERT_NO_FATAL_FAILURE(WaitForShardedSubscribe());
    ASSERT_EQ(GetPendingCommands().size(), 1);
    EXPECT_EQ(GetPendingCommands().front()->control.force_server_id, GetServerId(2));
    EXPECT_EQ(GetBalancingStatistics()->attempts, 1);
}

UTEST_F(ReplicaMigrationTest, LateAckWaitsForAutomaticUnsubscribeOnSharedConnection) {
    ASSERT_NO_FATAL_FAILURE(StartReplicaMigration());
    std::vector<std::string> messages;
    Ssubscribe("test", {}, [&](const auto&, const auto& message) {
        messages.push_back(message);
        return storages::redis::impl::Sentinel::Outcome::kOk;
    });
    const auto other = GetPendingCommands().at(0);
    ProcessCommands(GetServerId(1), true);

    // Only the slot of channel{tag} moves. A redundant SUNSUBSCRIBE can disconnect both channels.
    SplitSlotRanges();
    UpdateTopology(Clock::now());
    Recover();
    ProcessCommand(replica_, GetServerId(1), true);
    Flush();
    EXPECT_TRUE(GetSunsubscribedChannels().empty());
    PublishSharded(other, 1, "before");
    ProcessShardedUnsubscribe(replica_, GetServerId(1));
    ProcessShardedUnsubscribe(source_, GetServerId(0));
    Flush();
    ASSERT_EQ(GetPendingCommands().size(), 1);
    EXPECT_EQ(GetPendingCommands().front()->args.GetCommandAndChannel().channel, "channel{tag}");
    ProcessCommands(GetServerId(2), true);
    UpdateTopology();
    Recover();
    EXPECT_TRUE(GetSunsubscribedChannels().empty());
    EXPECT_EQ(GetSubscriptionServerId("channel{tag}"), GetServerId(2));
    PublishSharded(other, 1, "after");
    EXPECT_THAT(messages, ::testing::ElementsAre("before", "after"));
    ResetTokens();
}

UTEST_F(ReplicaMigrationTest, WaitsForObsoleteTargetCleanupBeforeRecoveringSlot) {
    ASSERT_NO_FATAL_FAILURE(StartReplicaMigration());
    SetGroupCommandControl(MasterOnly());
    SplitSlotRanges();
    UpdateTopology(Clock::now());
    Recover();
    EXPECT_TRUE(GetPendingCommands().empty());

    ProcessCommand(replica_, GetServerId(1), true);
    Flush();
    EXPECT_TRUE(GetPendingCommands().empty());
    EXPECT_TRUE(GetSunsubscribedChannels().empty());
    // No automatic notification arrived. Fall back to explicit cleanup after a stable interval.
    UpdateTopology();
    Recover();
    Recover();
    EXPECT_THAT(GetSunsubscribedChannels(), ::testing::ElementsAre("channel{tag}"));
    EXPECT_EQ(GetShardedSubscriptionsByHost().at(GetServerId(1).GetDescription()), 0);
    EXPECT_EQ(GetSubscriptionServerId("channel{tag}"), GetServerId(0));
    ProcessShardedUnsubscribe(replica_, GetServerId(1));
    Flush();
    ASSERT_EQ(GetPendingCommands().size(), 1);
    EXPECT_EQ(GetPendingCommands().front()->control.force_server_id, GetServerId(2));
    EXPECT_EQ(GetPendingCommands().front()->control.force_request_to_master, true);
    ProcessCommands(GetServerId(2), true);
    EXPECT_EQ(GetSubscriptionServerId("channel{tag}"), GetServerId(2));
    EXPECT_EQ(GetBalancingStatistics()->attempts, 1);
    EXPECT_EQ(GetBalancingStatistics()->errors, 1);
}

UTEST_F(ReplicaMigrationTest, FailedMoveRecoversSlotUsingLatestTopology) {
    ASSERT_NO_FATAL_FAILURE(StartReplicaMigration());
    MoveSlotsToSecondShard();
    Recover();
    EXPECT_TRUE(GetPendingCommands().empty());
    ProcessCommand(replica_, GetServerId(1), false);
    Flush();
    ASSERT_EQ(GetPendingCommands().size(), 1);
    const auto target = *GetPendingCommands().front()->control.force_server_id;
    EXPECT_TRUE(target == GetServerId(2) || target == GetServerId(3));
    EXPECT_TRUE(GetSunsubscribedChannels().empty());
    // A failed recovery can retry on the other node without losing the source.
    ProcessCommands(target, false);
    ASSERT_EQ(GetPendingCommands().size(), 1);
    const auto alternative = target == GetServerId(2) ? GetServerId(3) : GetServerId(2);
    EXPECT_EQ(GetPendingCommands().front()->control.force_server_id, alternative);
    EXPECT_EQ(GetSubscriptionServerId("channel{tag}"), GetServerId(0));
    EXPECT_TRUE(GetSunsubscribedChannels().empty());
    ProcessCommands(alternative, true);
    EXPECT_EQ(GetSubscriptionServerId("channel{tag}"), alternative);
    EXPECT_EQ(GetBalancingStatistics()->errors, 1);
}

UTEST_F(ReplicaMigrationTest, GroupChangeDoesNotPreemptAnInFlightMove) {
    ASSERT_NO_FATAL_FAILURE(StartReplicaMigration());
    SetGroupCommandControl(MasterOnly());
    BalanceByLoad();
    Recover();
    Repair();
    EXPECT_TRUE(GetPendingCommands().empty());
    EXPECT_TRUE(GetSunsubscribedChannels().empty());
    ProcessCommand(replica_, GetServerId(1), true);
    Flush();
    EXPECT_EQ(GetSubscriptionServerId("channel{tag}"), GetServerId(0));
    EXPECT_EQ(GetShardedSubscriptionsByHost().at(GetServerId(1).GetDescription()), 0);
    EXPECT_EQ(GetBalancingStatistics()->errors, 1);
}

UTEST_F(ReplicaMigrationTest, RevalidatesReplicaAckAfterSourceDisconnectsWithoutAnotherBalancePass) {
    ASSERT_NO_FATAL_FAILURE(StartReplicaMigration());

    ProcessCommand(source_, GetServerId(0), false);
    Flush();
    SetGroupCommandControl(MasterOnly());
    ProcessCommand(replica_, GetServerId(1), true);
    Flush();
    EXPECT_EQ(GetShardedSubscriptionsByHost().at(GetServerId(1).GetDescription()), 0);
    EXPECT_TRUE(GetPendingCommands().empty());
    EXPECT_TRUE(GetSubscriptionServerId("channel{tag}").IsAny());
    ProcessShardedUnsubscribe(replica_, GetServerId(1));
    Flush();
    ASSERT_EQ(GetPendingCommands().size(), 1);
    EXPECT_EQ(GetPendingCommands().front()->control.force_server_id, storages::redis::ServerId{});
    EXPECT_EQ(GetPendingCommands().front()->control.force_request_to_master, true);
    ProcessCommands(GetServerId(0), true);
    EXPECT_EQ(GetSubscriptionServerId("channel{tag}"), GetServerId(0));
}

UTEST_F(ReplicaMigrationTest, ReregisterDuringMoveUsesNewRole) {
    ASSERT_NO_FATAL_FAILURE(StartReplicaMigration());
    ResetTokens();
    Ssubscribe("channel{tag}", MasterOnly());
    ProcessCommand(replica_, GetServerId(1), true);
    Flush();
    ASSERT_EQ(GetSunsubscribedChannels().size(), 1);
    EXPECT_EQ(GetShardedSubscriptionsByHost().at(GetServerId(1).GetDescription()), 0);
    ProcessShardedUnsubscribe(replica_, GetServerId(1));
    Flush();

    ProcessCommand(source_, GetServerId(0), false);
    Flush();
    ASSERT_EQ(GetPendingCommands().size(), 1);
    EXPECT_EQ(GetPendingCommands().front()->control.force_request_to_master, true);
}

UTEST_F(SubscriptionTest, LoadBalanceRespectsUpdatedGroupMasterRoleAndChannelOverride) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    Ssubscribe("inherits{tag}");
    storages::redis::CommandControl channel_control;
    channel_control.force_request_to_master = false;
    Ssubscribe("overrides{tag}", channel_control);
    ProcessCommands();

    SetGroupCommandControl(MasterOnly());
    // A second callback must not override the first subscriber's routing policy.
    Ssubscribe("overrides{tag}", MasterOnly());

    BalanceByLoad();
    ASSERT_EQ(GetPendingCommands().size(), 1);
    const auto& command = *GetPendingCommands().front();
    EXPECT_EQ(command.args.GetCommandAndChannel().channel, "overrides{tag}");
    EXPECT_EQ(command.control.force_request_to_master, false);
    EXPECT_EQ(command.control.force_server_id, GetServerId(1));
    ProcessCommands(GetServerId(1), true);

    // Only the channel inheriting the master role is still on the hot node.
    BalanceByLoad();
    EXPECT_TRUE(GetPendingCommands().empty());
}

UTEST_F(SubscriptionTest, LoadBalanceFailedTargetKeepsCurrentSubscription) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    Subscribe("channel");
    ProcessCommands();
    BalanceByLoad();
    ASSERT_EQ(GetPendingCommands().size(), 1);
    const auto target = *GetPendingCommands().front()->control.force_server_id;
    ProcessCommands(target, false);
    EXPECT_TRUE(GetPendingCommands().empty());
    EXPECT_EQ(GetSubscriptionServerId("channel"), GetServerId(0));
    EXPECT_FALSE(GetSubscriptionsByHost().contains(GetServerId(0).GetDescription()));
    EXPECT_EQ(GetBalancingStatistics()->errors, 1);
    EXPECT_EQ(GetBalancingStatistics()->completed, 0);
}

UTEST_F(SubscriptionTest, LoadBalanceWaitsForTargetAfterSourceDisconnects) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    Subscribe("channel");
    ASSERT_EQ(GetPendingCommands().size(), 1);
    const auto source_command = GetPendingCommands().front();
    ProcessCommands();
    BalanceByLoad();
    ASSERT_EQ(GetPendingCommands().size(), 1);
    const auto target = *GetPendingCommands().front()->control.force_server_id;

    ProcessCommand(source_command, GetServerId(0), false);
    Flush();
    ASSERT_TRUE(GetBalancingStatistics());
    EXPECT_EQ(GetBalancingStatistics()->errors, 0);
    EXPECT_EQ(GetBalancingStatistics()->completed, 0);

    ProcessCommands(target, true);
    EXPECT_EQ(GetBalancingStatistics()->errors, 0);
    EXPECT_EQ(GetBalancingStatistics()->completed, 1);
}

UTEST_F(SubscriptionTest, TopologyVersionResetsBalancingSessions) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    // No subscription can move, but periodic passes still track the three ordinary pools.
    Subscribe("channel", MasterOnly());
    ProcessCommands();
    BalanceByLoad();
    EXPECT_TRUE(GetPendingCommands().empty());
    ASSERT_TRUE(GetBalancingStatistics());
    EXPECT_EQ(GetBalancingStatistics()->active_pools, 3);
    EXPECT_EQ(GetBalancingStatistics()->sessions_started, 3);
    UseNearlyBalancedLoads();
    Recover();
    EXPECT_EQ(GetBalancingStatistics()->active_pools, 3);
    BalanceByLoad();
    EXPECT_EQ(GetBalancingStatistics()->active_pools, 3);
    UpdateTopology();
    BalanceByLoad();
    EXPECT_EQ(GetBalancingStatistics()->active_pools, 0);
    EXPECT_EQ(GetBalancingStatistics()->sessions_started, 3);
}

UTEST_F(SubscriptionTest, LoadBalanceSharesBudgetAcrossCommands) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    Subscribe("channel");
    Psubscribe("channel*");
    Ssubscribe("channel{tag}");
    ProcessCommands();
    BalanceByLoad();
    EXPECT_EQ(GetPendingCommands().size(), 1);
}

UTEST_F(SubscriptionTest, MinimumLoadBlocksAllSubscriptionCommands) {
    ASSERT_NO_FATAL_FAILURE(InitLoadTopology());
    Subscribe("channel");
    Psubscribe("channel*");
    Ssubscribe("channel{tag}");
    ProcessCommands();
    for (std::uint64_t cycle = 1; cycle <= 2; ++cycle) {
        BalanceByLoad(500);
        EXPECT_TRUE(GetPendingCommands().empty());
        const auto statistics = GetBalancingStatistics();
        ASSERT_TRUE(statistics);
        EXPECT_EQ(statistics->low_load, 3 * cycle);
        EXPECT_EQ(statistics->attempts, 0);
        EXPECT_EQ(statistics->no_migration_pair, 0);
    }
}

USERVER_NAMESPACE_END
