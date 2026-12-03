#pragma once

#include <atomic>
#include <memory>

#include <storages/redis/impl/cluster_topology.hpp>
#include <storages/redis/impl/connection_kind.hpp>
#include <storages/redis/impl/redis.hpp>
#include <storages/redis/impl/redis_stats.hpp>
#include <storages/redis/impl/shard.hpp>
#include <userver/compiler/impl/lifetime.hpp>
#include <userver/storages/redis/health_check_param.hpp>

#include <userver/storages/redis/base.hpp>

#include <userver/rcu/rcu.hpp>
#include <userver/utils/retry_budget.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::redis::impl {

class TopologyHolderBase {
public:
    using HostPort = std::string;

    virtual void Init() = 0;
    virtual void Start() = 0;
    virtual void Stop() = 0;
    virtual bool WaitReadyOnce(
        engine::Deadline deadline,
        WaitConnectedMode mode,
        ConnectionKind kind = ConnectionKind::kCommand
    ) = 0;
    virtual bool IsReady(const HealthCheckParams& params, ConnectionKind kind = ConnectionKind::kCommand) const = 0;
    virtual rcu::ReadablePtr<ClusterTopology, rcu::ExclusiveRcuTraits> GetTopology() const = 0;
    virtual void SendUpdateClusterTopology() = 0;
    virtual std::shared_ptr<Redis> GetRedisInstance(const HostPort& host_port, ConnectionKind kind) const = 0;
    virtual void GetStatistics(SentinelStatistics& stats, const MetricsSettings& settings) const = 0;

    virtual void SetCommandsBufferingSettings(CommandsBufferingSettings settings) = 0;
    virtual void SetReplicationMonitoringSettings(ReplicationMonitoringSettings settings) = 0;
    virtual void SetRetryBudgetSettings(const utils::RetryBudgetSettings& settings) = 0;
    virtual void SetConnectionInfo(const std::vector<ConnectionInfoInt>& info_array) = 0;

    virtual boost::signals2::signal<void(HostPort, ConnectionKind, Redis::State)>& GetSignalNodeStateChanged()
        USERVER_IMPL_LIFETIME_BOUND = 0;
    virtual boost::signals2::signal<void(size_t)>& GetSignalTopologyChanged() = 0;
    virtual void UpdateCredentials(const Credentials& credentials) = 0;
    virtual Credentials GetCredentials() = 0;

    virtual std::string GetReadinessInfo(ConnectionKind kind = ConnectionKind::kCommand) const = 0;
    virtual ~TopologyHolderBase() = default;

protected:
    using CallbackToken = std::shared_ptr<std::atomic<bool>>;

    CallbackToken GetCallbackToken() const { return callbacks_enabled_; }
    void DisableCallbacks() noexcept { callbacks_enabled_->store(false, std::memory_order_release); }
    static bool AreCallbacksEnabled(const CallbackToken& token) noexcept {
        return token->load(std::memory_order_acquire);
    }

private:
    CallbackToken callbacks_enabled_{std::make_shared<std::atomic<bool>>(true)};
};

}  // namespace storages::redis::impl

USERVER_NAMESPACE_END
