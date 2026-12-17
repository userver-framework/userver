#pragma once

#include <array>
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <userver/rcu/rcu_map.hpp>
#include <userver/storages/redis/base.hpp>

#include <storages/redis/impl/cluster_shard.hpp>
#include <storages/redis/impl/cluster_slots_query.hpp>
#include <storages/redis/impl/connection_kind.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::redis::impl {

template <typename K>
struct SingleWriterRcuMapTraits : rcu::DefaultRcuMapTraits<K> {
    using MutexType = rcu::ExclusiveRcuTraits::MutexType;
    using DeleterType = rcu::SyncDeleter;
};

class RedisConnectionHolder;
using NodesStorage = rcu::RcuMap<std::string, RedisConnectionHolder, SingleWriterRcuMapTraits<std::string>>;

class ClusterTopology {
public:
    static constexpr auto kUnknownShard = SentinelImpl::kUnknownShard;

    ClusterTopology() = default;
    ClusterTopology(ClusterTopology&&) = default;
    ClusterTopology(const ClusterTopology&) = delete;
    ClusterTopology& operator=(ClusterTopology&&) = default;
    ClusterTopology& operator=(const ClusterTopology&) = delete;

    ClusterTopology(
        size_t version,
        std::chrono::steady_clock::time_point timestamp,
        ClusterShardHostInfos infos,
        const std::shared_ptr<engine::ev::ThreadPool>& redis_thread_pool,
        const NodesStorage& nodes
    );
    ~ClusterTopology();

    size_t GetShardIndexBySlot(uint16_t slot) const {
        if (cluster_shards_.empty()) {
            return kUnknownShard;
        }
        return slot_to_shard_.at(slot);
    }

    std::optional<size_t> GetShardByHostPort(const std::string& host_port) const {
        auto it = host_port_to_shard_.find(host_port);
        if (it == host_port_to_shard_.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    /// Track subscription sources that outlive their entry in the slot map.
    void TrackSubscriptionSources(const ClusterTopology& previous, const NodesStorage& nodes);

    /// Includes former members for detecting slot moves only. Never use this for routing.
    std::optional<size_t> GetSubscriptionSourceShard(const std::string& host_port) const;

    const ClusterShard& GetClusterShardByIndex(size_t index) const {
        if (index == kUnknownShard) {
            return super_shard_;
        }
        if (index >= GetShardsCount()) {
            /// Choose safe index in case of decreased shards count since command
            /// initiated. Return "supershard" so make request to random host, then on
            /// MOVED we will do retry to correct host.
            return super_shard_;
        }
        return cluster_shards_.at(index);
    }

    bool IsReady(const HealthCheckParams& params, ConnectionKind kind = ConnectionKind::kCommand) const;
    std::string GetReadinessInfo(ConnectionKind kind = ConnectionKind::kCommand) const;

    bool HasSameInfos(const ClusterShardHostInfos& infos) const;

    const ClusterShardHostInfos& GetShardInfos() const { return infos_; }

    /// Only move subscriptions when each node belongs to exactly one shard.
    bool CanMoveSubscriptions() const { return !cluster_shards_.empty() && !has_ambiguous_nodes_; }

    size_t GetVersion() const { return version_; }
    size_t GetShardsCount() const { return cluster_shards_.size(); }
    std::chrono::steady_clock::time_point GetTimestamp() const { return timestamp_; }

    std::unordered_map<ServerId, size_t, ServerIdHasher> GetAvailableServersWeighted(
        size_t shard_idx,
        bool with_master,
        const CommandControl& cc
    ) const;

    std::vector<ClusterShard::RedisConnectionPtr> GetAvailableSubscriptionNodes() const;

private:
    ClusterShardHostInfos infos_;
    std::array<uint16_t, kClusterHashSlots> slot_to_shard_{};

    /// Special "Shard" containing all instances of cluster, master - is 0-shard
    /// master.
    ClusterShard super_shard_;
    std::vector<ClusterShard> cluster_shards_;
    std::unordered_map<std::string, size_t> host_port_to_shard_{};
    std::unordered_map<std::string, size_t> former_subscription_sources_;
    bool has_ambiguous_nodes_{false};
    size_t version_ = 0;
    std::chrono::steady_clock::time_point timestamp_{};
};

const std::string& GetShardName(size_t shard_index);

}  // namespace storages::redis::impl

USERVER_NAMESPACE_END
