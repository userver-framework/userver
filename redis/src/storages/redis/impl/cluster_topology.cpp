#include "cluster_topology.hpp"

#include <userver/utils/algo.hpp>

#include <storages/redis/impl/cluster_shard.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::redis::impl {

ClusterTopology::ClusterTopology(
    size_t version,
    std::chrono::steady_clock::time_point timestamp,
    ClusterShardHostInfos infos,
    const std::shared_ptr<engine::ev::ThreadPool>& /*redis_thread_pool*/,
    const NodesStorage& nodes
)
    : infos_(std::move(infos)),
      version_(version),
      timestamp_(timestamp)
{
    {
        size_t all_instances_count = 0;
        for (const auto& info : infos_) {
            /// +1 for master
            all_instances_count += info.slaves.size() + 1;
        }

        auto host_port_to_string = [](const std::pair<std::string, int>& host_port) {
            return host_port.first + ":" + std::to_string(host_port.second);
        };
        cluster_shards_.reserve(infos_.size());

        ClusterShard::RedisConnectionPtr super_master;
        std::vector<ClusterShard::RedisConnectionPtr> super_replicas;
        super_replicas.reserve(all_instances_count);

        for (const auto& info : infos_) {
            const auto current_shard = cluster_shards_.size();
            const auto& master_host_port = host_port_to_string(info.master.HostPort());
            /// Throws rcu::MissingKeyException on missing key in nodes
            std::shared_ptr<const RedisConnectionHolder> master = nodes[master_host_port];
            std::vector<std::shared_ptr<const RedisConnectionHolder>> replicas;
            replicas.reserve(info.slaves.size());
            for (const auto& replica : info.slaves) {
                auto host_port = host_port_to_string(replica.HostPort());
                /// Throws rcu::MissingKeyException on missing key in nodes
                replicas.push_back(nodes[host_port]);
                host_port_to_shard_[host_port] = current_shard;
            }
            host_port_to_shard_[master_host_port] = current_shard;

            if (!super_master) {
                super_master = master;
            } else {
                super_replicas.push_back(master);
            }
            super_replicas.insert(super_replicas.end(), replicas.begin(), replicas.end());
            cluster_shards_.emplace_back(current_shard, std::move(master), std::move(replicas), info.master.Name());
        }
        has_ambiguous_nodes_ = host_port_to_shard_.size() != all_instances_count;
        super_shard_ = ClusterShard(kUnknownShard, std::move(super_master), std::move(super_replicas), std::nullopt);
    }

    {
        size_t shard_index = 0;
        for (const auto& info : infos_) {
            for (const auto& interval : info.slot_intervals) {
                for (size_t i = interval.slot_min; i <= interval.slot_max; ++i) {
                    slot_to_shard_[i] = shard_index;
                }
            }
            ++shard_index;
        }
    }

    UASSERT(!cluster_shards_.empty());
}

ClusterTopology::~ClusterTopology() = default;

void ClusterTopology::TrackSubscriptionSources(const ClusterTopology& previous, const NodesStorage& nodes) {
    if (!CanMoveSubscriptions() || !previous.CanMoveSubscriptions()) {
        return;
    }

    // Shard indices can change when slots move. Match shards by the nodes they still share.
    std::vector<std::optional<size_t>> successors(previous.GetShardsCount());
    std::vector<std::optional<size_t>> predecessors(GetShardsCount());
    for (const auto& [host, shard] : host_port_to_shard_) {
        if (const auto old = previous.GetShardByHostPort(host)) {
            auto& successor = successors[*old];
            auto& predecessor = predecessors[shard];
            if ((successor && *successor != shard) || (predecessor && *predecessor != *old)) {
                return;  // Ambiguous membership. Treat missing sources as possible slot moves.
            }
            successor = shard;
            predecessor = old;
        }
    }
    // Keep this history only while the driver still tracks the node.
    for (const auto& [host, node] : nodes) {
        if (host_port_to_shard_.contains(host)) {
            continue;
        }
        const auto old = previous.GetSubscriptionSourceShard(host);
        if (old && successors[*old]) {
            former_subscription_sources_.emplace(host, *successors[*old]);
        }
    }
}

std::optional<size_t> ClusterTopology::GetSubscriptionSourceShard(const std::string& host_port) const {
    if (const auto shard = GetShardByHostPort(host_port)) {
        return shard;
    }
    return utils::FindOptional(former_subscription_sources_, host_port);
}

bool ClusterTopology::IsReady(const HealthCheckParams& params, ConnectionKind kind) const {
    if (cluster_shards_.empty()) {
        return false;
    }

    const size_t shards_count = cluster_shards_.size();
    const size_t failed_shards = std::ranges::count_if(cluster_shards_, [&params, kind](const auto& shard) {
        return !shard.IsReady(params.mode, kind);
    });

    if (params.max_failed_shards && failed_shards <= params.max_failed_shards) {
        return true;
    }

    const auto percent_failed = static_cast<float>(failed_shards) / shards_count * 100;
    if (params.max_failed_shards_percent && percent_failed <= params.max_failed_shards_percent) {
        return true;
    }

    return failed_shards == 0;
}

std::string ClusterTopology::GetReadinessInfo(ConnectionKind kind) const {
    std::string result = "Shards readiness: [";
    bool at_least_one_is_fine = false;
    for (const auto& shard : cluster_shards_) {
        const auto master_ready = shard.IsReady(WaitConnectedMode::kMaster, kind);
        const auto replica_ready = shard.IsReady(WaitConnectedMode::kSlave, kind);
        fmt::format_to(
            std::back_inserter(result),
            "{{master: {}, replicas: {}}},",
            master_ready,
            replica_ready

        );
        at_least_one_is_fine = (at_least_one_is_fine || master_ready || replica_ready);
    }
    result += "]";

    if (!at_least_one_is_fine) {
        result += ". Failed to connect to the Redis shards";
    }

    return result;
}

bool ClusterTopology::HasSameInfos(const ClusterShardHostInfos& infos) const {
    /// other fields calculated from infos_
    if (infos_.size() != infos.size()) {
        return false;
    }
    for (size_t i = 0; i < infos.size(); ++i) {
        const auto& l = infos_[i];
        const auto& r = infos[i];
        if (l.master.HostPort() != r.master.HostPort()) {
            return false;
        }
        if (l.slaves.size() != r.slaves.size()) {
            return false;
        }
        for (size_t j = 0; j < l.slaves.size(); ++j) {
            const auto& lslave = l.slaves[j];
            const auto& rslave = r.slaves[j];
            if (lslave.HostPort() != rslave.HostPort()) {
                return false;
            }
        }
        if (l.slot_intervals != r.slot_intervals) {
            return false;
        }
    }
    return true;
}

std::unordered_map<ServerId, size_t, ServerIdHasher> ClusterTopology::GetAvailableServersWeighted(
    size_t shard_idx,
    bool with_master,
    const CommandControl& cc
) const {
    if (shard_idx == kUnknownShard) {
        return super_shard_.GetAvailableServersWeighted(with_master, cc);
    }
    return cluster_shards_.at(shard_idx).GetAvailableServersWeighted(with_master, cc);
}

std::vector<ClusterShard::RedisConnectionPtr> ClusterTopology::GetAvailableSubscriptionNodes() const {
    return super_shard_.GetSubscriptionLoadNodes();
}

const std::string& GetShardName(size_t shard_index) {
    static const size_t kMaxClusterShards = 500;
    static const std::vector<std::string> kNames = [] {
        std::vector<std::string> shard_names;
        shard_names.reserve(kMaxClusterShards);
        for (size_t i = 0; i < kMaxClusterShards; ++i) {
            auto number = std::to_string(i);
            if (number.size() < 2) {
                number.insert(0, "0");
            }
            auto name = "shard" + number;
            shard_names.push_back(std::move(name));
        }
        return shard_names;
    }();
    return kNames.at(shard_index);
}

}  // namespace storages::redis::impl

USERVER_NAMESPACE_END
