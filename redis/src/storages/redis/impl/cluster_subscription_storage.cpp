#include "cluster_subscription_storage.hpp"

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <utility>

#include <userver/logging/log.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/rand.hpp>

#include <storages/redis/impl/cluster_topology.hpp>
#include <storages/redis/impl/command.hpp>
#include <storages/redis/impl/keyshard.hpp>
#include <storages/redis/impl/subscription_rebalance_scheduler.hpp>
#include <userver/storages/redis/reply.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::redis::impl {

namespace {

std::vector<std::vector<ServerId>> GetAvailablePools(const ClusterTopology& topology) {
    // Each node belongs to one shard. The last pool covers the whole cluster for SUBSCRIBE and PSUBSCRIBE.
    const auto shards = topology.GetShardsCount();
    std::vector<std::vector<ServerId>> pools(shards + 1);
    for (std::size_t shard = 0; shard < shards; ++shard) {
        auto& pool = pools[shard];
        pool = topology.GetClusterShardByIndex(shard).GetAvailableSubscriptionServers();
        pools.back().insert(pools.back().end(), pool.begin(), pool.end());
    }
    return pools;
}

}  // namespace

template <typename Map, typename Callback>
void ClusterSubscriptionStorage::RegisterSubscriber(
    Map& map,
    const ChannelName& channel_name,
    Callback cb,
    const CommandControl& control,
    SubscriptionId id
) {
    storage_impl_.AssertInEvThread();
    const auto [it, inserted] = map.try_emplace(channel_name.channel, ClusterTopology::kUnknownShard);
    if (inserted && channel_name.kind == SubscriptionKind::kSharded) {
        indexed_channel_count_.reset();
    }
    auto& channel_info = it->second;
    // Cleanup can outlive the last callback. The first new subscriber sets the routing policy again.
    if (inserted || (topology_provider_ && channel_info.callbacks.empty())) {
        channel_info.control = control;
    }
    channel_info.active_fsm_count = 1;
    const auto& fsm = channel_info.info.fsm;
    if (!inserted) {
        fsm->OnEvent(shard_subscriber::Event{
            .type = shard_subscriber::Event::Type::kSubscribeRequested,
            .server_id = {},
        });
    }
    storage_impl_.ReadActions(fsm, channel_name);
    const auto& policy = topology_provider_ ? control : channel_info.control;
    channel_info.callbacks.try_emplace(id, std::move(cb), policy.force_request_to_master);
}

ClusterSubscriptionStorage::ClusterSubscriptionStorage(
    const engine::ev::ThreadControl& thread_control,
    size_t shards_count,
    TopologyProvider topology_provider,
    SubscriptionRecoverySettings recovery
)
    : storage_impl_(thread_control, shards_count, *this),
      topology_provider_(std::move(topology_provider)),
      recovery_watcher_(thread_control, this),
      slot_recovery_delay_(recovery.slot_recovery_delay),
      slot_recovery_timer_(thread_control, this),
      master_repair_timer_(thread_control, this)
{
    if (topology_provider_) {
        recovery_watcher_.Init([](struct ev_loop*, ev_async* watcher, int) noexcept {
            try {
                static_cast<ClusterSubscriptionStorage*>(watcher->data)->RecoverSubscriptions();
            } catch (const std::exception& ex) {
                LOG_LIMITED_WARNING() << "Redis subscription recovery failed: " << ex;
            }
        });
        recovery_watcher_.StartAsync();
        slot_recovery_timer_.Init(
            [](struct ev_loop*, ev_timer* timer, int) noexcept {
                auto& storage = *static_cast<ClusterSubscriptionStorage*>(timer->data);
                const auto guard = storage.slot_recovery_timer_.StopWithinEvCallback();
                storage.slot_recovery_pending_ = false;
                storage.RequestRecovery();
            },
            {},
            {}
        );
        master_repair_timer_.Init(
            [](struct ev_loop*, ev_timer* timer, int) noexcept {
                try {
                    static_cast<ClusterSubscriptionStorage*>(timer->data)->RepairMasterSubscriptions();
                } catch (const std::exception& ex) {
                    LOG_LIMITED_WARNING() << "Redis subscription master repair failed: " << ex;
                }
            },
            recovery.master_repair_interval,
            recovery.master_repair_interval
        );
        master_repair_timer_.StartAsync();
    } else {
        rebalance_scheduler_ = std::make_unique<
            SubscriptionRebalanceScheduler>(thread_control, *this, ClusterTopology::kUnknownShard);
    }
}

ClusterSubscriptionStorage::~ClusterSubscriptionStorage() { Stop(); }

void ClusterSubscriptionStorage::HandleSubscriptionReply(
    shard_subscriber::Fsm& fsm,
    const ChannelName& name,
    const shard_subscriber::Event& event
) {
    if (!topology_provider_) {
        return SubscriptionStorageBase::HandleSubscriptionReply(fsm, name, event);
    }
    const auto sub = GetSubscription(name);
    if (sub.fsm.get() != &fsm) {
        return;  // A queued reply from an earlier registration.
    }

    const auto topology = topology_provider_();
    const auto target = fsm.GetRebalanceTarget(event);
    const bool was_ready = fsm.CanBeRebalanced();
    if (!target.IsAny() && event.type == shard_subscriber::Event::Type::kSubscribeReplyOk &&
        (event.server_id != target || !sub.AcceptsTarget(*topology, target)))
    {
        fsm.RejectSubscribeAck(event);
        CleanUpRejectedTarget(*topology, sub);
    } else {
        fsm.OnEvent(event);
    }
    const auto failed_target = fsm.GetCurrentServerId() != target ? target : ServerId{};
    if (!target.IsAny() && sub.move == Move::kLoad) {
        if (failed_target.IsAny()) {
            ++statistics_.completed;
        } else {
            ++statistics_.errors;
        }
    }
    // The slot may have moved while we were waiting for the old UNSUBSCRIBE.
    // Recheck just this channel even if no more topology notifications arrive.
    if (!was_ready) {
        RecoverSubscription(*topology, sub, /*batch=*/nullptr, failed_target);
    }
}

bool ClusterSubscriptionStorage::SubscriptionRef::IsEligible(const ClusterTopology& topology, ServerId server) const {
    const auto owner = topology.GetShardByHostPort(server.GetDescription());
    if (!owner || (kind == SubscriptionKind::kSharded && *owner != GetPool(topology))) {
        return false;
    }
    // A queued ACK can outlive its connection even if the address is still in the topology.
    const auto& shard = topology.GetClusterShardByIndex(*owner);
    return master_only ? shard.GetAvailableSubscriptionMaster() == server : shard.IsSubscriptionServerAvailable(server);
}

bool ClusterSubscriptionStorage::SubscriptionRef::AcceptsTarget(const ClusterTopology& topology, ServerId server)
    const {
    if (!IsEligible(topology, server)) {
        return false;
    }
    // Recovery may no longer be necessary after a slot rollback or a change in routing policy.
    const auto source = fsm->GetCurrentServerId();
    return move == Move::kLoad || source.IsAny() || !IsEligible(topology, source);
}

void ClusterSubscriptionStorage::SetShardsCount(size_t shards_count) {
    storage_impl_.RunSync([this, shards_count] { storage_impl_.SetShardsCount(shards_count); });
}

void ClusterSubscriptionStorage::SetSubscribeCallback(CommandCb cb) {
    storage_impl_.RunSync([this, cb = std::move(cb)]() mutable { storage_impl_.subscribe_callback = std::move(cb); });
}

void ClusterSubscriptionStorage::SetUnsubscribeCallback(CommandCb cb) {
    storage_impl_.RunSync([this, cb = std::move(cb)]() mutable { storage_impl_.unsubscribe_callback = std::move(cb); });
}

void ClusterSubscriptionStorage::SetShardedSubscribeCallback(ShardedCommandCb cb) {
    storage_impl_.RunSync([this, cb = std::move(cb)]() mutable {
        storage_impl_.sharded_subscribe_callback = std::move(cb);
    });
}

void ClusterSubscriptionStorage::SetShardedUnsubscribeCallback(ShardedCommandCb cb) {
    storage_impl_.RunSync([this, cb = std::move(cb)]() mutable {
        storage_impl_.sharded_unsubscribe_callback = std::move(cb);
    });
}

SubscriptionToken ClusterSubscriptionStorage::Subscribe(
    const std::string& channel,
    Sentinel::UserMessageCallback cb,
    CommandControl control
) {
    return storage_impl_.RunSync([this, &channel, cb = std::move(cb), control = std::move(control)]() mutable {
        return storage_impl_.Subscribe(channel, std::move(cb), std::move(control));
    });
}

SubscriptionToken ClusterSubscriptionStorage::Psubscribe(
    const std::string& pattern,
    Sentinel::UserPmessageCallback cb,
    CommandControl control
) {
    return storage_impl_.RunSync([this, &pattern, cb = std::move(cb), control = std::move(control)]() mutable {
        return storage_impl_.Psubscribe(pattern, std::move(cb), std::move(control));
    });
}

SubscriptionToken ClusterSubscriptionStorage::Ssubscribe(
    const std::string& pattern,
    Sentinel::UserMessageCallback cb,
    CommandControl control
) {
    return storage_impl_.RunSync([this, &pattern, cb = std::move(cb), control = std::move(control)]() mutable {
        return storage_impl_.Ssubscribe(pattern, std::move(cb), std::move(control));
    });
}

void ClusterSubscriptionStorage::Unsubscribe(SubscriptionId subscription_id) {
    storage_impl_.RunSync([this, subscription_id] {
        const auto result = storage_impl_.Unsubscribe(subscription_id);
        if (topology_provider_ && result.routing_changed) {
            const auto topology = topology_provider_();
            RecoverSubscription(*topology, GetSubscription(*result.routing_changed));
        }
    });
}

void ClusterSubscriptionStorage::Stop() {
    master_repair_timer_.Stop();
    recovery_watcher_.Stop();
    if (rebalance_scheduler_) {
        rebalance_scheduler_->Stop();
    }
    storage_impl_.Stop();
    slot_recovery_timer_.Stop();
}

RawPubsubClusterStatistics ClusterSubscriptionStorage::GetStatistics() const {
    return storage_impl_.RunSync([this] {
        RawPubsubClusterStatistics ret;
        if (topology_provider_) {
            ret.balancing = statistics_;
        }
        /// We need only one shard's stats because GetShardStatistics() for ClusterSubscriptionStorage returns shared
        /// stats for all real shards.
        if (storage_impl_.GetShardsCount() > 0) {
            ret.by_shard.push_back(storage_impl_.GetShardStatistics(0));
        }
        return ret;
    });
}

void ClusterSubscriptionStorage::SetCommandControl(const CommandControl& control) {
    storage_impl_.RunSync([this, control] {
        const bool was_master_only = storage_impl_.RequestsMaster({});
        storage_impl_.SetCommandControl(control);
        // A replica may now be usable for a slot whose master is unavailable.
        if (topology_provider_ && was_master_only && !storage_impl_.RequestsMaster({})) {
            RequestRecovery();
        }
    });
}

void ClusterSubscriptionStorage::SetRebalanceMinInterval(std::chrono::milliseconds interval) {
    if (rebalance_scheduler_) {
        rebalance_scheduler_->SetRebalanceMinInterval(interval);
    }
}

void ClusterSubscriptionStorage::RequestRebalance(size_t /*shard_idx*/, ServerWeights weights) {
    UASSERT(rebalance_scheduler_);
    rebalance_scheduler_->RequestRebalance(std::move(weights));
}

std::size_t ClusterSubscriptionStorage::SubscriptionRef::GetPool(const ClusterTopology& topology) const {
    return kind == SubscriptionKind::kSharded
               ? topology.GetShardIndexBySlot(HashSlot(channel))
               : topology.GetShardsCount();
}

template <typename Channel>
ClusterSubscriptionStorage::SubscriptionRef ClusterSubscriptionStorage::GetSubscription(
    const std::string& name,
    SubscriptionKind kind,
    Channel& channel
) {
    return {name, channel.info.fsm, channel.move, kind, storage_impl_.RequestsMaster(channel.control)};
}

ClusterSubscriptionStorage::SubscriptionRef ClusterSubscriptionStorage::GetSubscription(const ChannelName& name) {
    return storage_impl_.WithChannel(name, [&](auto& channel) {
        return GetSubscription(name.channel, name.kind, channel);
    });
}

template <typename Visitor>
void ClusterSubscriptionStorage::ForEachClusterWideSubscription(Visitor visit) {
    storage_impl_.AssertInEvThread();
    const auto visit_map = [&](auto& map, SubscriptionKind kind) {
        for (auto& [name, channel] : map) {
            if (!channel.callbacks.empty()) {
                visit(GetSubscription(name, kind, channel));
            }
        }
    };
    visit_map(storage_impl_.callback_map, SubscriptionKind::kChannel);
    visit_map(storage_impl_.pattern_callback_map, SubscriptionKind::kPattern);
}

template <typename Visitor>
void ClusterSubscriptionStorage::ForEachSubscription(Visitor visit) {
    ForEachClusterWideSubscription(visit);
    for (auto& [name, channel] : storage_impl_.sharded_callback_map) {
        if (!channel.callbacks.empty()) {
            visit(GetSubscription(name, SubscriptionKind::kSharded, channel));
        }
    }
}

void ClusterSubscriptionStorage::ResetIfTopologyChanged(const ClusterTopology& topology) {
    if (topology_version_ != topology.GetVersion()) {
        pool_sessions_.clear();
        recovery_shards_.clear();
        statistics_.active_pools = 0;
        topology_version_ = topology.GetVersion();
    }
}

void ClusterSubscriptionStorage::RebalanceByLoad(
    const SubscriptionServerLoads& loads,
    const SubscriptionBalancingSettings& settings,
    std::chrono::steady_clock::time_point now
) {
    storage_impl_.AssertInEvThread();
    const auto topology = topology_provider_();
    ResetIfTopologyChanged(*topology);
    if (!topology->CanMoveSubscriptions() || now - topology->GetTimestamp() < settings.rebalance_interval) {
        return;
    }
    const auto pools = GetAvailablePools(*topology);
    std::vector<SubscriptionBalanceCandidate> candidates;
    std::vector<SubscriptionRef> subscriptions;
    ForEachSubscription([&](const SubscriptionRef& sub) {
        if (sub.master_only || !sub.fsm->CanBeRebalanced()) {
            return;
        }
        const auto source = sub.fsm->GetCurrentServerId();
        candidates.push_back({source, sub.GetPool(*topology), sub.fsm->GetCurrentServerTimePoint()});
        subscriptions.push_back(sub);
    });
    auto plan = PlanSubscriptionBalance(candidates, pools, loads, pool_sessions_, settings, now, [] {
        return utils::RandRange(1.0);
    });
    pool_sessions_ = std::move(plan.pool_sessions);
    statistics_.AccountPlan(plan);
    for (const auto& move : plan.moves) {
        StartMove(subscriptions.at(move.candidate), move.target, Move::kLoad);
    }
}

void ClusterSubscriptionStorage::RequestRecovery(std::optional<std::size_t> shard) {
    storage_impl_.AssertInEvThread();
    if (shard && *shard < recovery_shards_.size()) {
        recovery_shards_[*shard].notified = true;
    } else {
        // Routing changes may require recovery even if availability is unchanged.
        recovery_shards_.clear();
    }
    recovery_watcher_.Send();
}

struct ClusterSubscriptionStorage::RecoveryBatch {
    const ServerWeights& available;
    std::vector<ServerId> targets{};

    ServerId PickTarget() {
        UASSERT(!available.empty());
        if (targets.empty()) {
            targets.reserve(available.size());
            for (const auto& [server, weight] : available) {
                targets.push_back(server);
            }
        }
        return targets[utils::RandRange(targets.size())];
    }
};

std::size_t ClusterSubscriptionStorage::RecoverSubscriptions() {
    storage_impl_.AssertInEvThread();
    const auto topology = topology_provider_();
    ResetIfTopologyChanged(*topology);
    if (!topology->CanMoveSubscriptions()) {
        return 0;
    }
    const auto shards = topology->GetShardsCount();
    const bool full = recovery_shards_.empty();
    if (full) {
        recovery_shards_.resize(shards);
        indexed_channel_count_.reset();
    }
    const bool notified = std::ranges::any_of(recovery_shards_, &RecoveryShard::notified);
    bool changed = false;
    std::size_t visited = 0;
    for (std::size_t i = 0; i < shards; ++i) {
        auto& shard = recovery_shards_[i];
        if (notified && !std::exchange(shard.notified, false)) {
            continue;
        }
        auto available = topology->GetAvailableServersWeighted(i, /*with_master=*/true, {});
        if (!full && shard.available == available) {
            continue;
        }
        changed = true;
        UpdateShardedChannelIndex(*topology);
        RecoveryBatch batch{available};
        for (const auto& name : shard.channels) {
            auto& channel = storage_impl_.sharded_callback_map.at(name);
            const auto sub = GetSubscription(name, SubscriptionKind::kSharded, channel);
            // Cleanup may outlive the last subscriber.
            CleanUpRejectedTarget(*topology, sub);
            if (!channel.callbacks.empty()) {
                ++visited;
                RecoverSubscription(*topology, sub, &batch);
            }
        }
        shard.available = std::move(available);
    }
    if (changed && (!storage_impl_.callback_map.empty() || !storage_impl_.pattern_callback_map.empty())) {
        const auto
            available = topology->GetAvailableServersWeighted(ClusterTopology::kUnknownShard, /*with_master=*/true, {});
        RecoveryBatch batch{available};
        ForEachClusterWideSubscription([&](const SubscriptionRef& sub) {
            ++visited;
            RecoverSubscription(*topology, sub, &batch);
        });
    }
    return visited;
}

void ClusterSubscriptionStorage::UpdateShardedChannelIndex(const ClusterTopology& topology) {
    // Inserts invalidate the index. A change in size also catches erasures after a late UNSUBSCRIBE.
    // Only keep names here. The FSM and the routing policy can change between notifications.
    const auto& channels = storage_impl_.sharded_callback_map;
    if (indexed_channel_count_ == channels.size()) {
        return;
    }
    for (auto& shard : recovery_shards_) {
        shard.channels.clear();
    }
    for (const auto& [name, channel] : channels) {
        recovery_shards_[topology.GetShardIndexBySlot(HashSlot(name))].channels.push_back(name);
    }
    indexed_channel_count_ = channels.size();
}

void ClusterSubscriptionStorage::RecoverSubscription(
    const ClusterTopology& topology,
    const SubscriptionRef& sub,
    RecoveryBatch* batch,
    ServerId failed_target
) {
    if (!topology.CanMoveSubscriptions() || !sub.fsm->CanBeRebalanced()) {
        return;
    }
    const auto source = sub.fsm->GetCurrentServerId();
    if (batch && (batch->available.empty() || batch->available.contains(source))) {
        return;
    }
    if (sub.master_only) {
        // Only slot moves require recovery here. The master repair timer handles role changes.
        if (sub.kind != SubscriptionKind::kSharded) {
            return;
        }
        const auto shard = sub.GetPool(topology);
        if (topology.GetSubscriptionSourceShard(source.GetDescription()) == shard) {
            return;
        }
        const auto master = topology.GetClusterShardByIndex(shard).GetAvailableSubscriptionMaster();
        if (master && *master != failed_target) {
            StartRecovery(topology, sub, *master);
        }
        return;
    }

    if (batch) {
        return StartRecovery(topology, sub, batch->PickTarget());
    }
    // A single reply normally needs no recovery. Check the source before scanning the cluster.
    if (sub.IsEligible(topology, source)) {
        return;
    }
    const auto shard = sub.kind == SubscriptionKind::kSharded ? sub.GetPool(topology) : ClusterTopology::kUnknownShard;
    auto targets = topology.GetClusterShardByIndex(shard).GetAvailableSubscriptionServers();
    if (!failed_target.IsAny() && targets.size() > 1) {
        std::erase(targets, failed_target);
    }
    if (!targets.empty()) {
        StartRecovery(topology, sub, targets[utils::RandRange(targets.size())]);
    }
}

void ClusterSubscriptionStorage::RepairMasterSubscriptions() {
    storage_impl_.AssertInEvThread();
    const auto topology = topology_provider_();
    if (!topology->CanMoveSubscriptions()) {
        return;
    }
    const auto shards = topology->GetShardsCount();
    std::vector<std::optional<ServerId>> masters(shards);
    std::optional<ServerId> any_master;
    for (std::size_t i = 0; i < shards; ++i) {
        masters[i] = topology->GetClusterShardByIndex(i).GetAvailableSubscriptionMaster();
        if (!any_master) {
            any_master = masters[i];
        }
    }
    if (!any_master) {
        return;
    }
    ForEachSubscription([&](const SubscriptionRef& sub) {
        if (!sub.master_only || !sub.fsm->CanBeRebalanced()) {
            return;
        }
        const auto source = sub.fsm->GetCurrentServerId();
        // A connection can outlive its shard. Only cluster-wide subscriptions
        // can fall back to another master if the source shard disappears.
        auto target = any_master;
        if (sub.kind == SubscriptionKind::kSharded) {
            target = masters[sub.GetPool(*topology)];
        } else if (const auto owner = topology->GetShardByHostPort(source.GetDescription())) {
            target = masters[*owner].value_or(*any_master);
        }
        if (target && *target != source) {
            StartRecovery(*topology, sub, *target);
        }
    });
}

void ClusterSubscriptionStorage::StartRecovery(
    const ClusterTopology& topology,
    const SubscriptionRef& sub,
    ServerId target
) {
    if (!WaitForAutomaticUnsubscribe(topology, sub, sub.fsm->GetCurrentServerId())) {
        StartMove(sub, target, Move::kRecovery);
    }
}

void ClusterSubscriptionStorage::CleanUpRejectedTarget(const ClusterTopology& topology, const SubscriptionRef& sub) {
    const auto rejected = sub.fsm->GetRejectedTarget();
    if (!rejected.IsAny() && !WaitForAutomaticUnsubscribe(topology, sub, rejected)) {
        sub.fsm->UnsubscribeRejectedTarget();
        storage_impl_.ReadActions(sub.fsm, sub.GetName());
    }
}

bool ClusterSubscriptionStorage::WaitForAutomaticUnsubscribe(
    const ClusterTopology& topology,
    const SubscriptionRef& sub,
    ServerId server
) {
    if (sub.kind != SubscriptionKind::kSharded) {
        return false;
    }
    const auto age = std::chrono::steady_clock::now() - topology.GetTimestamp();
    if (age >= slot_recovery_delay_ ||
        topology.GetSubscriptionSourceShard(server.GetDescription()) == sub.GetPool(topology))
    {
        return false;
    }
    // Redis sends sunsubscribe when a slot moves. An explicit SUNSUBSCRIBE to the old
    // owner can return MOVED and disconnect every subscription on that connection.
    if (!slot_recovery_pending_) {
        slot_recovery_pending_ = true;
        slot_recovery_timer_.Set(slot_recovery_delay_ - age, {});
        slot_recovery_timer_.StartAsync();
    }
    return true;
}

void ClusterSubscriptionStorage::StartMove(const SubscriptionRef& sub, ServerId target, Move move) {
    auto& fsm = *sub.fsm;
    fsm.OnEvent(shard_subscriber::Event{
        .type = shard_subscriber::Event::Type::kRebalanceRequested,
        .server_id = target,
    });
    sub.move = move;
    if (move == Move::kLoad) {
        ++statistics_.attempts;
    }
    storage_impl_.ReadActions(sub.fsm, sub.GetName());
}

void ClusterSubscriptionStorage::DoRebalance(size_t shard_idx, ServerWeights weights) {
    storage_impl_.RunSync([this, shard_idx, weights = std::move(weights)]() mutable {
        if (shard_idx >= storage_impl_.GetShardsCount() && shard_idx != ClusterTopology::kUnknownShard) {
            throw std::runtime_error(
                "requested rebalance for non-existing shard (" + std::to_string(shard_idx) +
                " >= " + std::to_string(storage_impl_.GetShardsCount()) + ')'
            );
        }
        storage_impl_.DoRebalance(shard_idx, std::move(weights));
    });
}

void ClusterSubscriptionStorage::SubscribeImpl(
    const std::string& channel,
    Sentinel::UserMessageCallback cb,
    CommandControl control,
    SubscriptionId id
) {
    const ChannelName channel_name{channel, SubscriptionKind::kChannel};
    RegisterSubscriber(storage_impl_.callback_map, channel_name, std::move(cb), control, id);
}

void ClusterSubscriptionStorage::SsubscribeImpl(
    const std::string& channel,
    Sentinel::UserMessageCallback cb,
    CommandControl control,
    SubscriptionId id
) {
    const ChannelName channel_name{channel, SubscriptionKind::kSharded};
    RegisterSubscriber(storage_impl_.sharded_callback_map, channel_name, std::move(cb), control, id);
}

void ClusterSubscriptionStorage::PsubscribeImpl(
    const std::string& pattern,
    Sentinel::UserPmessageCallback cb,
    CommandControl control,
    SubscriptionId id
) {
    const ChannelName channel_name{pattern, SubscriptionKind::kPattern};
    RegisterSubscriber(storage_impl_.pattern_callback_map, channel_name, std::move(cb), control, id);
}

const std::string& ClusterSubscriptionStorage::GetShardName(size_t shard_idx) const {
    return impl::GetShardName(shard_idx);
}

}  // namespace storages::redis::impl

USERVER_NAMESPACE_END
