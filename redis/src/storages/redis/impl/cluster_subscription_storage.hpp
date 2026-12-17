#pragma once

#include <chrono>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <engine/ev/watcher.hpp>

#include <userver/rcu/rcu.hpp>

#include "shard_subscription_fsm.hpp"
#include "subscription_balancing.hpp"
#include "subscription_statistics.hpp"
#include "subscription_storage.hpp"

USERVER_NAMESPACE_BEGIN

namespace storages::redis::impl {

class ClusterTopology;

struct SubscriptionRecoverySettings {
    std::chrono::milliseconds slot_recovery_delay{SubscriptionBalancingSettings{}.rebalance_interval};
    std::chrono::milliseconds master_repair_interval{std::chrono::seconds{30}};
};

class ClusterSubscriptionStorage : public SubscriptionStorageBase {
public:
    using TopologyProvider = std::function<rcu::ReadablePtr<ClusterTopology, rcu::ExclusiveRcuTraits>()>;

    ClusterSubscriptionStorage(
        const engine::ev::ThreadControl& thread_control,
        size_t shards_count,
        TopologyProvider topology_provider = {},
        SubscriptionRecoverySettings recovery = {}
    );

    ~ClusterSubscriptionStorage() override;

    void SetSubscribeCallback(CommandCb) override;
    void SetUnsubscribeCallback(CommandCb) override;
    void SetShardedSubscribeCallback(ShardedCommandCb) override;
    void SetShardedUnsubscribeCallback(ShardedCommandCb) override;

    SubscriptionToken Subscribe(const std::string& channel, Sentinel::UserMessageCallback cb, CommandControl control)
        override;
    SubscriptionToken Psubscribe(const std::string& pattern, Sentinel::UserPmessageCallback cb, CommandControl control)
        override;
    SubscriptionToken Ssubscribe(const std::string& pattern, Sentinel::UserMessageCallback cb, CommandControl control)
        override;

    void Unsubscribe(SubscriptionId subscription_id) override;
    void Stop() override;
    RawPubsubClusterStatistics GetStatistics() const override;
    void SetCommandControl(const CommandControl& control) override;
    void SetRebalanceMinInterval(std::chrono::milliseconds interval) override;
    void RequestRebalance(size_t shard_idx, ServerWeights weights) override;
    void DoRebalance(size_t shard_idx, ServerWeights weights) override;

    // Load balancing, recovery and master repair run on the sentinel event loop.
    void RebalanceByLoad(
        const SubscriptionServerLoads& loads,
        const SubscriptionBalancingSettings& settings,
        std::chrono::steady_clock::time_point now
    );

    // Coalesce node notifications on the sentinel event loop. Omit the shard to recheck all routes.
    void RequestRecovery(std::optional<std::size_t> shard = std::nullopt);

    // Returns the number of subscriptions examined.
    std::size_t RecoverSubscriptions();

    void RepairMasterSubscriptions();

    void SetShardsCount(size_t shards_count) override;
    const std::string& GetShardName(size_t shard_idx) const override;

protected:
    void SubscribeImpl(
        const std::string& channel,
        Sentinel::UserMessageCallback cb,
        CommandControl control,
        SubscriptionId external_id
    ) override;
    void SsubscribeImpl(
        const std::string& channel,
        Sentinel::UserMessageCallback cb,
        CommandControl control,
        SubscriptionId external_id
    ) override;
    void PsubscribeImpl(
        const std::string& pattern,
        Sentinel::UserPmessageCallback cb,
        CommandControl control,
        SubscriptionId external_id
    ) override;

private:
    template <typename Map, typename Callback>
    void RegisterSubscriber(
        Map& map,
        const ChannelName& channel_name,
        Callback cb,
        const CommandControl& control,
        SubscriptionId id
    );

    void HandleSubscriptionReply(
        shard_subscriber::Fsm& fsm,
        const ChannelName& name,
        const shard_subscriber::Event& event
    ) override;

    void ResetIfTopologyChanged(const ClusterTopology& topology);

    enum class Move {
        kLoad,
        kRecovery,
    };

    struct SubscriptionRef {
        const std::string& channel;
        const FsmPtr& fsm;
        Move& move;
        SubscriptionKind kind;
        bool master_only;

        ChannelName GetName() const { return {channel, kind}; }

        bool IsEligible(const ClusterTopology& topology, ServerId server) const;

        bool AcceptsTarget(const ClusterTopology& topology, ServerId server) const;

        std::size_t GetPool(const ClusterTopology& topology) const;
    };

    template <typename Channel>
    SubscriptionRef GetSubscription(const std::string& name, SubscriptionKind kind, Channel& channel);

    SubscriptionRef GetSubscription(const ChannelName& name);

    template <typename Visitor>
    void ForEachClusterWideSubscription(Visitor visit);

    template <typename Visitor>
    void ForEachSubscription(Visitor visit);

    void UpdateShardedChannelIndex(const ClusterTopology& topology);

    struct RecoveryBatch;

    void RecoverSubscription(
        const ClusterTopology& topology,
        const SubscriptionRef& sub,
        RecoveryBatch* batch = nullptr,
        ServerId failed_target = {}
    );

    void StartRecovery(const ClusterTopology& topology, const SubscriptionRef& sub, ServerId target);

    bool WaitForAutomaticUnsubscribe(const ClusterTopology& topology, const SubscriptionRef& sub, ServerId server);

    void CleanUpRejectedTarget(const ClusterTopology& topology, const SubscriptionRef& sub);

    void StartMove(const SubscriptionRef& subscription, ServerId target, Move move);

    template <typename Callback>
    struct ChannelInfo {
        struct Subscriber {
            Callback callback;
            std::optional<bool> force_request_to_master;
        };

        explicit ChannelInfo(size_t shard_idx)
            : info(shard_idx)
        {}

        std::map<SubscriptionId, Subscriber> callbacks;
        CommandControl control;
        ShardChannelInfo info;
        Move move{Move::kRecovery};  // Only used while the FSM waits for a move reply.
        size_t active_fsm_count{0};

        void RefreshRouting() {
            // Subscription IDs increase in registration order.
            control.force_request_to_master = callbacks.begin()->second.force_request_to_master;
        }

        const ShardChannelInfo& GetInfo(size_t /*shard_idx*/) const { return info; }

        ShardChannelInfo& GetInfo(size_t /*shard_idx*/) { return info; }
    };

    using CallbackMap = std::unordered_map<std::string, ChannelInfo<Sentinel::UserMessageCallback>>;
    using PcallbackMap = std::unordered_map<std::string, ChannelInfo<Sentinel::UserPmessageCallback>>;

    SubscriptionStorageImpl<CallbackMap, PcallbackMap> storage_impl_;

    const TopologyProvider topology_provider_;
    SubscriptionBalancingStatistics statistics_;
    std::unique_ptr<SubscriptionRebalanceScheduler> rebalance_scheduler_;
    std::optional<std::size_t> topology_version_;
    std::vector<SubscriptionBalanceSession> pool_sessions_;

    struct RecoveryShard {
        ServerWeights available;
        std::vector<std::string> channels;
        bool notified{false};
    };

    std::vector<RecoveryShard> recovery_shards_;
    std::optional<std::size_t> indexed_channel_count_;
    engine::ev::Watcher<ev_async> recovery_watcher_;
    const std::chrono::milliseconds slot_recovery_delay_;
    engine::ev::Watcher<ev_timer> slot_recovery_timer_;
    bool slot_recovery_pending_{false};
    engine::ev::Watcher<ev_timer> master_repair_timer_;
};

}  // namespace storages::redis::impl

USERVER_NAMESPACE_END
