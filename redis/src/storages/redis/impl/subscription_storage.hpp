#pragma once

#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include <engine/ev/thread_control.hpp>
#include <storages/redis/impl/sentinel.hpp>
#include <userver/logging/log.hpp>
#include <userver/utils/rand.hpp>

#include "command_admission.hpp"
#include "redis.hpp"
#include "shard_subscription_fsm.hpp"
#include "subscription_statistics.hpp"

USERVER_NAMESPACE_BEGIN

namespace storages::redis::impl {

using SubscriptionId = size_t;

class SubscriptionStorageBase;
class SubscriptionRebalanceScheduler;

class SubscriptionToken {
public:
    SubscriptionToken() = delete;
    SubscriptionToken(SubscriptionStorageBase& storage, SubscriptionId subscription_id);
    SubscriptionToken(SubscriptionToken&& token) noexcept;
    SubscriptionToken(const SubscriptionToken& token) = delete;

    SubscriptionToken& operator=(SubscriptionToken&& token) noexcept;
    SubscriptionToken& operator=(const SubscriptionToken& token) = delete;

    bool Subscribed() const { return subscription_id_ != 0; }

    ~SubscriptionToken();

    /// Drops the callback and asks Redis to unsubscribe. A rejected Redis command is only
    /// logged: the token is released from destructors, where throwing kills the process.
    void Unsubscribe() noexcept;

private:
    SubscriptionStorageBase& storage_;
    SubscriptionId subscription_id_{0};
};

class SubscriptionStorageBase {
public:
    using ServerWeights = std::unordered_map<ServerId, size_t, ServerIdHasher>;
    using CommandCb = std::function<void(size_t shard, CommandPtr command)>;
    using ShardedCommandCb = std::function<void(const std::string& channel, CommandPtr command)>;

    enum class SubscriptionKind {
        kChannel,  ///< SUBSCRIBE to an exact channel name.
        kPattern,  ///< PSUBSCRIBE to channels matching a pattern.
        kSharded,  ///< SSUBSCRIBE to a channel on the shard that owns its slot.
    };

    struct ChannelName {
        std::string channel;
        SubscriptionKind kind;
    };

    virtual ~SubscriptionStorageBase() = default;

    virtual void SetSubscribeCallback(CommandCb) = 0;
    virtual void SetUnsubscribeCallback(CommandCb) = 0;
    virtual void SetShardedSubscribeCallback(ShardedCommandCb) = 0;
    virtual void SetShardedUnsubscribeCallback(ShardedCommandCb) = 0;

    virtual SubscriptionToken Subscribe(
        const std::string& channel,
        Sentinel::UserMessageCallback cb,
        CommandControl control
    ) = 0;
    virtual SubscriptionToken Psubscribe(
        const std::string& pattern,
        Sentinel::UserPmessageCallback cb,
        CommandControl control
    ) = 0;
    virtual SubscriptionToken Ssubscribe(
        const std::string& pattern,
        Sentinel::UserMessageCallback cb,
        CommandControl control
    ) = 0;

    virtual void Unsubscribe(SubscriptionId subscription_id) = 0;

    virtual void Stop() = 0;

    virtual RawPubsubClusterStatistics GetStatistics() const = 0;

    virtual void SetCommandControl(const CommandControl& control) = 0;
    virtual void SetRebalanceMinInterval(std::chrono::milliseconds interval) = 0;

    virtual void RequestRebalance(size_t shard_idx, ServerWeights weights) = 0;

    virtual void DoRebalance(size_t shard_idx, ServerWeights weights) = 0;

    virtual void SetShardsCount(size_t /*shards_count*/) = 0;

    virtual const std::string& GetShardName(size_t shard_idx) const = 0;

    ///{ Methods for implementing SubscriptionStorageSwitcher.
    ///  Do NOT use them anywhere else. This methods will be removed after
    ///  experiment
    virtual void SubscribeImpl(
        const std::string& channel,
        Sentinel::UserMessageCallback cb,
        CommandControl control,
        SubscriptionId external_id
    ) = 0;
    virtual void SsubscribeImpl(
        const std::string& channel,
        Sentinel::UserMessageCallback cb,
        CommandControl control,
        SubscriptionId external_id
    ) = 0;
    virtual void PsubscribeImpl(
        const std::string& pattern,
        Sentinel::UserPmessageCallback cb,
        CommandControl control,
        SubscriptionId external_id
    ) = 0;
    ///}

    using FsmPtr = std::shared_ptr<shard_subscriber::Fsm>;

    struct ShardChannelInfo {
        explicit ShardChannelInfo(size_t shard_idx)
            : fsm(std::make_shared<shard_subscriber::Fsm>(shard_idx))
        {}

        FsmPtr fsm;
        PubsubChannelStatistics statistics;

        PubsubChannelStatistics GetStatistics() const {
            PubsubChannelStatistics stats(statistics);
            stats.server_id = fsm->GetCurrentServerId();
            stats.subscription_timestamp = fsm->GetCurrentServerTimePoint();
            return stats;
        }

        void AccountMessage(ServerId server_id, size_t message_size);
        void AccountDiscardedByOverflow(size_t discarded);
    };

protected:
    struct UnsubscribeResult {
        bool removed{false};
        std::optional<ChannelName> routing_changed{};
    };

    using MessageCallback = std::function<void(ServerId, const std::string& channel, const std::string& message)>;
    using PmessageCallback = std::function<
        void(ServerId, const std::string& pattern, const std::string& channel, const std::string& message)>;

    using SubscribedCallbackOutcome = Sentinel::Outcome;

    struct RebalanceState {
        RebalanceState(size_t shard_idx, ServerWeights weights);

        const size_t shard_idx;
        ServerWeights weights;
        size_t sum_weights{0};
        size_t total_connections{0};
        // Use std::map instead of std::unordered_map because we rely on fact that
        // iterators are never invalidated on inserts in RebalanceMoveSubscriptions
        // method
        std::map<ServerId, std::vector<std::pair<ChannelName, FsmPtr>>> subscriptions_by_server;
        std::map<ServerId, size_t> need_subscription_count;
    };

    virtual void HandleSubscriptionReply(
        shard_subscriber::Fsm& fsm,
        const ChannelName& name,
        const shard_subscriber::Event& event
    );

    template <typename CallbackMap, typename PcallbackMap>
    class SubscriptionStorageImpl {
    public:
        SubscriptionStorageImpl(
            const engine::ev::ThreadControl& thread_control,
            size_t shards_count,
            SubscriptionStorageBase& implemented
        )
            : thread_control_(thread_control),
              shards_count_(shards_count),
              implemented_(implemented)
        {}

        template <typename Func>
        auto RunSync(Func&& func) const -> std::invoke_result_t<Func&> {
            return thread_control_.RunInEvLoopSyncWithResult(std::forward<Func>(func));
        }

        void Stop();
        void AssertInEvThread() const { UASSERT(thread_control_.IsCurrentThread()); }

        UnsubscribeResult Unsubscribe(SubscriptionId subscription_id);

        void ReadActions(FsmPtr fsm, const ChannelName& channel_name);

        void HandleChannelAction(
            const FsmPtr& fsm,
            const shard_subscriber::Action& action,
            const ChannelName& channel_name
        );

        void HandleServerStateChanged(
            const std::shared_ptr<shard_subscriber::Fsm>& fsm,
            const ChannelName& channel_name,
            ServerId server_id,
            shard_subscriber::Event::Type event_type,
            std::size_t subscribe_request_id
        );

        template <class Map>
        void DeleteChannel(Map& callback_map, const ChannelName& channel_name, const FsmPtr& fsm);

        template <class Map>
        UnsubscribeResult DoUnsubscribe(Map& callback_map, SubscriptionId id, SubscriptionKind kind);

        CommandPtr PrepareUnsubscribeCommand(const ChannelName& channel_name);

        enum class SubscriberEvent { kSubscriberConnected, kSubscriberDisconnected };
        static shard_subscriber::Event::Type EventTypeFromSubscriberEvent(SubscriberEvent event);

        using SubscribeCb = std::function<void(ServerId, SubscriberEvent event)>;
        CommandPtr PrepareSubscribeCommand(const ChannelName& channel_name, SubscribeCb cb, size_t shard_idx);

        void OnMessage(ServerId server_id, const std::string& channel, const std::string& message, size_t shard_idx);
        void OnPmessage(
            ServerId server_id,
            const std::string& pattern,
            const std::string& channel,
            const std::string& message,
            size_t shard_idx
        );
        void OnSmessage(ServerId server_id, const std::string& channel, const std::string& message, size_t shard_idx);
        size_t GetChannelsCountApprox() const;
        PubsubShardStatistics GetShardStatistics(size_t shard_idx) const;
        RawPubsubClusterStatistics GetStatistics() const;

        template <typename Map>
        static void RebalanceGatherSubscriptions(RebalanceState& state, Map& callback_map, SubscriptionKind kind);

        void RebalanceCalculateNeedCount(RebalanceState& state);

        void RebalanceMoveSubscriptions(RebalanceState& state);

        bool RequestsMaster(const CommandControl& control) const {
            return control.force_request_to_master
                .value_or(common_command_control_.force_request_to_master.value_or(false));
        }

        void SetCommandControl(const CommandControl& control);
        void DoRebalance(size_t shard_idx, ServerWeights weights);
        SubscriptionToken Subscribe(
            const std::string& channel,
            Sentinel::UserMessageCallback cb,
            CommandControl control
        );
        SubscriptionToken Ssubscribe(
            const std::string& channel,
            Sentinel::UserMessageCallback cb,
            CommandControl control
        );
        SubscriptionToken Psubscribe(
            const std::string& channel,
            Sentinel::UserPmessageCallback cb,
            CommandControl control
        );

        SubscriptionId GetNextSubscriptionId();

        template <typename Visitor>
        decltype(auto) WithChannel(const ChannelName& name, Visitor visit) {
            if (name.kind == SubscriptionKind::kSharded) {
                return visit(sharded_callback_map.at(name.channel));
            }
            if (name.kind == SubscriptionKind::kPattern) {
                return visit(pattern_callback_map.at(name.channel));
            }
            return visit(callback_map.at(name.channel));
        }

        std::size_t GetShardsCount() const noexcept {
            AssertInEvThread();
            return shards_count_;
        }
        void SetShardsCount(std::size_t shards_count) {
            AssertInEvThread();
            shards_count_ = shards_count;
        }

        void ClearCallbackMaps() {
            AssertInEvThread();
            callback_map.clear();
            pattern_callback_map.clear();
            sharded_callback_map.clear();
        }

        // NOLINTBEGIN(misc-non-private-member-variables-in-classes)
        CommandCb subscribe_callback;
        CommandCb unsubscribe_callback;
        ShardedCommandCb sharded_subscribe_callback;
        ShardedCommandCb sharded_unsubscribe_callback;

        CallbackMap callback_map;
        PcallbackMap pattern_callback_map;
        CallbackMap sharded_callback_map;
        // NOLINTEND(misc-non-private-member-variables-in-classes)

    private:
        template <typename Map, typename... Args>
        void DispatchMessage(
            Map& subscriptions,
            const std::string& name,
            ServerId server_id,
            size_t shard_idx,
            const std::string& message,
            const Args&... args
        );

        template <typename Func>
        void RunAsync(Func&& func) {
            auto admission_permit = callback_admission_.TryAcquire();
            if (!admission_permit) {
                return;
            }
            thread_control_.RunInEvLoopAsync([func = std::forward<Func>(func)]() mutable noexcept {
                try {
                    std::invoke(func);
                } catch (const std::exception& ex) {
                    LOG_ERROR() << "Failed to process asynchronous subscription event: " << ex;
                }
            });
        }

        mutable engine::ev::ThreadControl thread_control_;
        CommandAdmission callback_admission_;
        CommandControl common_command_control_;
        std::size_t shards_count_{0};
        SubscriptionStorageBase& implemented_;
        SubscriptionId next_subscription_id_{1};
    };
};

class SubscriptionStorage : public SubscriptionStorageBase {
public:
    SubscriptionStorage(const engine::ev::ThreadControl& thread_control, std::vector<std::string> shard_names);
    ~SubscriptionStorage() override;

    void SetSubscribeCallback(CommandCb) override;
    void SetUnsubscribeCallback(CommandCb) override;
    void SetShardedSubscribeCallback(ShardedCommandCb) override;
    void SetShardedUnsubscribeCallback(ShardedCommandCb) override;

    SubscriptionToken Subscribe(const std::string& channel, Sentinel::UserMessageCallback cb, CommandControl control)
        override;
    SubscriptionToken Ssubscribe(const std::string& channel, Sentinel::UserMessageCallback cb, CommandControl control)
        override;
    SubscriptionToken Psubscribe(const std::string& pattern, Sentinel::UserPmessageCallback cb, CommandControl control)
        override;

    void Unsubscribe(SubscriptionId subscription_id) override;

    void Stop() override;

    RawPubsubClusterStatistics GetStatistics() const override;

    void SetCommandControl(const CommandControl& control) override;
    void SetRebalanceMinInterval(std::chrono::milliseconds interval) override;

    void RequestRebalance(size_t shard_idx, ServerWeights weights) override;

    void DoRebalance(size_t shard_idx, ServerWeights weights) override;

    void SetShardsCount(size_t /*shards_count*/) override {}
    const std::string& GetShardName(size_t shard_idx) const override;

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
    void SubscribeToAllShards(
        Map& subscriptions,
        const ChannelName& channel_name,
        Callback cb,
        CommandControl control,
        SubscriptionId id
    );

    /* We could use Fsm per shard (single Fsm for all channels), but in
     * this case it would be hard to create new subscriptions for shards
     * with Fsms in transition states (e.g. previous subscription
     * requests are sent, we're waiting for the reply). So use
     * independent Fsms for distinct channels.
     */
    struct ChannelInfo {
        std::map<SubscriptionId, Sentinel::UserMessageCallback> callbacks;
        CommandControl control;
        // shard -> Fsm
        std::vector<ShardChannelInfo> info;
        size_t active_fsm_count{0};

        const ShardChannelInfo& GetInfo(size_t shard_idx) const { return info[shard_idx]; }
        ShardChannelInfo& GetInfo(size_t shard_idx) { return info[shard_idx]; }
    };
    struct PChannelInfo {
        std::map<SubscriptionId, Sentinel::UserPmessageCallback> callbacks;
        CommandControl control;
        // shard -> Fsm
        std::vector<ShardChannelInfo> info;
        size_t active_fsm_count{0};

        const ShardChannelInfo& GetInfo(size_t shard_idx) const { return info[shard_idx]; }
        ShardChannelInfo& GetInfo(size_t shard_idx) { return info[shard_idx]; }
    };

    // (p)channel -> subscription_id -> callback
    using CallbackMap = std::map<std::string, ChannelInfo>;
    using PcallbackMap = std::map<std::string, PChannelInfo>;

    SubscriptionStorageImpl<CallbackMap, PcallbackMap> storage_impl_;
    const std::vector<std::string> shard_names_;
    std::vector<std::unique_ptr<SubscriptionRebalanceScheduler>> rebalance_schedulers_;
};

}  // namespace storages::redis::impl

USERVER_NAMESPACE_END
