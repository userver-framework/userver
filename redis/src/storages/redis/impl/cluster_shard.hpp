#pragma once

#include <array>
#include <memory>
#include <optional>
#include <vector>

#include <userver/rcu/rcu_map.hpp>
#include <userver/storages/redis/base.hpp>
#include <userver/storages/redis/fwd.hpp>
#include <userver/storages/redis/wait_connected_mode.hpp>
#include <userver/utils/rand.hpp>

#include <storages/redis/impl/command.hpp>
#include <storages/redis/impl/connection_kind.hpp>
#include <storages/redis/impl/redis_connection_holder.hpp>
#include <storages/redis/impl/sentinel_query.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::redis::impl {

class ClusterShard {
public:
    using RedisPtr = std::shared_ptr<Redis>;
    using RedisConnectionPtr = std::shared_ptr<const RedisConnectionHolder>;
    using ServersWeighted = std::unordered_map<ServerId, size_t, ServerIdHasher>;

    ClusterShard()
        : current_(utils::RandRange(std::numeric_limits<size_t>::max()))
    {}
    ClusterShard(
        size_t shard,
        RedisConnectionPtr master,
        std::vector<RedisConnectionPtr> replicas,
        std::optional<std::string> shard_name
    )
        : replicas_(std::move(replicas)),
          master_(std::move(master)),
          shard_(shard),
          shard_name_(std::move(shard_name))
    {}
    ClusterShard(const ClusterShard& other) = delete;
    ClusterShard(ClusterShard&& other) noexcept
        : replicas_(std::move(other.replicas_)),
          master_(std::move(other.master_)),
          current_(other.current_.load()),
          shard_(other.shard_) {}
    ClusterShard& operator=(const ClusterShard& other) = delete;
    ClusterShard& operator=(ClusterShard&& other) noexcept;
    bool IsReady(WaitConnectedMode mode, ConnectionKind kind = ConnectionKind::kCommand) const;
    bool AsyncCommand(CommandPtr command) const;
    void GetConnStats(bool master, ConnStateStatistic& stats) const;
    void GetCommandsCounter(bool master, size_t& stats) const;
    const std::optional<std::string>& GetName() const { return shard_name_; }

    ServersWeighted GetAvailableServersWeighted(bool with_master, const CommandControl& command_control) const;

    /// Return the master's subscription connection ID if the connection is available.
    std::optional<ServerId> GetAvailableSubscriptionMaster() const;

    /// Check that this exact subscription connection is still available on the shard.
    bool IsSubscriptionServerAvailable(ServerId server) const;

    std::vector<ServerId> GetAvailableSubscriptionServers() const;

    std::vector<RedisConnectionPtr> GetSubscriptionLoadNodes() const;

private:
    static void GetNearestServersPing(
        const CommandControl& command_control,
        std::vector<RedisConnectionPtr>& instances,
        ConnectionKind kind
    );

    /// Return the master for writes or the requested connection for reads, if present.
    RedisPtr GetAvailableServer(ServerId server, bool read_only, ConnectionKind kind) const;

    std::vector<RedisConnectionPtr> GetAvailableServers(const CommandControl& command_control, ConnectionKind kind)
        const;

    static RedisPtr GetInstance(
        const std::vector<RedisConnectionPtr>& instances,
        bool is_retry,
        size_t start_idx,
        size_t attempt,
        bool is_nearest_ping_server,
        size_t best_dc_count,
        bool consider_ping,
        ConnectionKind kind,
        size_t* pinstance_idx
    );

    std::vector<RedisConnectionPtr> MakeReadonlyWithMasters() const;
    bool IsMasterReady(ConnectionKind kind) const;
    bool IsReplicaReady(ConnectionKind kind) const;

    std::vector<RedisConnectionPtr> replicas_;
    RedisConnectionPtr master_;
    mutable std::atomic_size_t current_{0};
    size_t shard_{0};
    std::optional<std::string> shard_name_;
};

size_t GetStartIndex(
    const CommandControl& command_control,
    size_t attempt,
    bool is_nearest_ping_server,
    size_t prev_instance_idx,
    size_t current,
    size_t servers_count
);
}  // namespace storages::redis::impl

USERVER_NAMESPACE_END
