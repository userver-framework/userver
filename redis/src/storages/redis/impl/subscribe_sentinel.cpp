#include <storages/redis/impl/sentinel.hpp>

#include <memory>
#include <utility>

#include <userver/utils/assert.hpp>

#include <storages/redis/impl/cluster_subscription_storage.hpp>
#include <storages/redis/impl/cluster_topology.hpp>
#include <storages/redis/impl/sentinel_impl.hpp>
#include <storages/redis/impl/subscription_load_monitor.hpp>
#include <storages/redis/impl/subscription_storage.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::redis::impl {

void Sentinel::InitSubscriptionStorage(const std::vector<std::string>& shards) {
    if (IsInClusterMode()) {
        const bool balance_by_load = impl_->BalancesSubscriptionsByLoad();
        ClusterSubscriptionStorage::TopologyProvider topology;
        if (balance_by_load) {
            topology = [this] { return impl_->GetTopology(); };
        }
        auto storage = std::make_unique<ClusterSubscriptionStorage>(
            GetSentinelThreadControl(),
            shards.size(),
            std::move(topology),
            SubscriptionRecoverySettings{.slot_recovery_delay = subscription_balancing_settings_.rebalance_interval}
        );
        if (balance_by_load) {
            load_balanced_storage_ = storage.get();
        }
        subscription_storage_ = std::move(storage);
    } else {
        subscription_storage_ = std::make_unique<SubscriptionStorage>(GetSentinelThreadControl(), shards);
    }
    subscription_storage_->SetCommandControl(GetSubscriptionCommandControl({}));
    subscription_storage_->SetUnsubscribeCallback([this](size_t shard, CommandPtr cmd) {
        AsyncCommand(cmd, false, shard);
    });
    subscription_storage_->SetSubscribeCallback([this](size_t shard, CommandPtr cmd) {
        AsyncCommand(cmd, false, shard);
    });
    subscription_storage_->SetShardedUnsubscribeCallback([this](const std::string& channel, CommandPtr cmd) {
        AsyncCommand(cmd, channel, false);
    });
    subscription_storage_->SetShardedSubscribeCallback([this](const std::string& channel, CommandPtr cmd) {
        AsyncCommand(cmd, channel, false);
    });
}

CommandControl Sentinel::GetSubscriptionCommandControl(const CommandControl& cc) const {
    const auto defaults = subscriber_default_command_control_.Read();
    return secdist_default_subscription_command_control_.MergeWith(*defaults)
        .MergeWith(cc)
        .MergeWith(testsuite_redis_control_);
}

CommandControl Sentinel::GetChannelSubscriptionControl(const CommandControl& overrides) const {
    auto control = GetSubscriptionCommandControl(overrides);
    // Registration can succeed long before an outstanding UNSUBSCRIBE allows the next send.
    CheckForcedShard(control);
    if (load_balanced_storage_) {
        // Resolve an inherited master role at migration time, together with the target node.
        control.force_request_to_master = overrides.force_request_to_master;
    }
    return control;
}

SubscriptionToken Sentinel::Subscribe(
    const std::string& channel,
    const UserMessageCallback& callback,
    CommandControl control
) {
    UINVARIANT(subscription_storage_, "Redis subscriptions are not enabled");
    return subscription_storage_->Subscribe(channel, callback, GetChannelSubscriptionControl(control));
}

SubscriptionToken Sentinel::Psubscribe(
    const std::string& pattern,
    const UserPmessageCallback& callback,
    CommandControl control
) {
    UINVARIANT(subscription_storage_, "Redis subscriptions are not enabled");
    return subscription_storage_->Psubscribe(pattern, callback, GetChannelSubscriptionControl(control));
}

SubscriptionToken Sentinel::Ssubscribe(
    const std::string& channel,
    const UserMessageCallback& callback,
    CommandControl control
) {
    UINVARIANT(subscription_storage_, "Redis subscriptions are not enabled");
    return subscription_storage_->Ssubscribe(channel, callback, GetChannelSubscriptionControl(control));
}

PubsubClusterStatistics Sentinel::GetSubscriberStatistics(const PubsubMetricsSettings& settings) const {
    auto raw = subscription_storage_->GetStatistics();
    PubsubClusterStatistics result(settings, per_channel_stats_enabled_);
    const auto level = subscription_balancing_settings_.metrics_level;
    if (raw.balancing && level != SubscriptionBalancingMetricsLevel::kOff) {
        result.completed_load_migrations = raw.balancing->completed;
        if (level == SubscriptionBalancingMetricsLevel::kFull) {
            result.balancing_details = raw.balancing;
        }
    }
    if (load_monitor_ && level == SubscriptionBalancingMetricsLevel::kFull) {
        result.load = load_monitor_->GetStatistics();
    }
    for (auto& shard : raw.by_shard) {
        result.by_shard.emplace(shard.shard_name, std::move(shard));
    }
    return result;
}

void Sentinel::SetSubscriberDefaultCommandControl(const CommandControl& cc) {
    CheckForcedShard(cc);
    subscriber_default_command_control_.Assign(cc);
    subscription_storage_->SetCommandControl(GetSubscriptionCommandControl({}));
}

void Sentinel::SetRebalanceMinInterval(std::chrono::milliseconds interval) {
    subscription_storage_->SetRebalanceMinInterval(interval);
}

void Sentinel::NotifyInstancesChanged(size_t shard) {
    if (!subscription_storage_) {
        return;
    }
    if (load_balanced_storage_) {
        load_balanced_storage_->RequestRecovery(shard);
        return;
    }
    const auto cc = GetSubscriptionCommandControl({});
    const auto with_master = IsInClusterMode() || cc.allow_reads_from_master.value_or(false);
    subscription_storage_->RequestRebalance(shard, GetAvailableServersWeighted(shard, with_master, cc));
}

void Sentinel::NotifyTopologyChanged(size_t shards_count) {
    if (subscription_storage_) {
        subscription_storage_->SetShardsCount(shards_count);
        if (load_balanced_storage_) {
            load_balanced_storage_->RequestRecovery();
        }
    }
}

void Sentinel::InitLoadMonitor() {
    if (subscription_balancing_settings_.strategy == SubscriptionBalancingStrategy::kNone) {
        return;
    }
    SubscriptionLoadMonitor::RebalanceCallback rebalance;
    if (load_balanced_storage_ && subscription_balancing_settings_.NeedsBalancePlan()) {
        rebalance = [this](const auto& loads, auto now) {
            load_balanced_storage_->RebalanceByLoad(loads, subscription_balancing_settings_, now);
        };
    }
    load_monitor_ = std::make_unique<SubscriptionLoadMonitor>(
        GetSentinelThreadControl(),
        subscription_balancing_settings_,
        [this] {
            const auto topology = impl_->GetTopology();
            return topology->GetAvailableSubscriptionNodes();
        },
        std::move(rebalance)
    );
}

}  // namespace storages::redis::impl

USERVER_NAMESPACE_END
