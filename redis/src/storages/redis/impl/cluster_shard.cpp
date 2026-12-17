#include "cluster_shard.hpp"

#include <limits>
#include <memory>
#include <vector>

#include <userver/formats/json.hpp>
#include <userver/logging/log.hpp>
#include <userver/testsuite/testpoint.hpp>
#include <userver/utils/assert.hpp>

#include "command_control_impl.hpp"

USERVER_NAMESPACE_BEGIN

namespace storages::redis::impl {

namespace {

bool IsNearestServerPing(const CommandControlImpl& control) {
    switch (control.strategy) {
        case CommandControl::Strategy::kEveryDc:
        case CommandControl::Strategy::kDefault:
            return false;
        case CommandControl::Strategy::kLocalDcConductor:
        case CommandControl::Strategy::kNearestServerPing:
            return true;
    }
    /* never reachable */
    UASSERT(false);
    return false;
}

}  // namespace

ClusterShard& ClusterShard::operator=(ClusterShard&& other) noexcept {
    if (&other == this) {
        return *this;
    }
    replicas_ = std::move(other.replicas_);
    master_ = std::move(other.master_);
    current_ = other.current_.load();
    shard_ = other.shard_;
    return *this;
}

bool ClusterShard::IsReady(WaitConnectedMode mode, ConnectionKind kind) const {
    switch (mode) {
        case WaitConnectedMode::kNoWait:
            return true;
        case WaitConnectedMode::kMaster:
            return IsMasterReady(kind);
        case WaitConnectedMode::kMasterOrSlave:
            return IsMasterReady(kind) || IsReplicaReady(kind);
        case WaitConnectedMode::kSlave:
            return IsReplicaReady(kind);
        case WaitConnectedMode::kMasterAndSlave:
            return IsMasterReady(kind) && IsReplicaReady(kind);
    }

    UINVARIANT(false, "Unexpected WaitConnectedMode value");
}

bool ClusterShard::AsyncCommand(CommandPtr command) const {
    const CommandControlImpl cc{command->control};
    const auto read_only = command->read_only;
    const auto kind =
        command->args.GetCommandCount() == 1 && command->args.begin()->IsSubscribesCommand()
            ? ConnectionKind::kSubscription
            : ConnectionKind::kCommand;

    if (!read_only || !cc.force_server_id.IsAny()) {
        if (const auto instance = GetAvailableServer(cc.force_server_id, read_only, kind)) {
            return instance->AsyncCommand(command);
        }
        return false;
    }

    const auto current = current_++;
    const auto& available_servers = GetAvailableServers(command->control, kind);
    const auto servers_count = available_servers.size();
    const auto is_nearest_ping_server = IsNearestServerPing(cc);
    const auto is_retry = command->counter != 0;
    const auto consider_ping = cc.consider_ping;

    const auto masters_count = 1;
    const auto max_attempts = replicas_.size() + masters_count + 1;
    for (size_t attempt = 0; attempt < max_attempts; attempt++) {
        const size_t start_idx = GetStartIndex(
            command->control,
            attempt,
            is_nearest_ping_server,
            command->instance_idx,
            current,
            servers_count
        );

        size_t idx = SentinelImpl::kDefaultPrevInstanceIdx;
        const auto instance = GetInstance(
            available_servers,
            is_retry,
            start_idx,
            attempt,
            is_nearest_ping_server,
            cc.best_dc_count,
            consider_ping,
            kind,
            &idx
        );
        if (!instance) {
            continue;
        }
        command->instance_idx = idx;
        if (instance->AsyncCommand(command)) {
            return true;
        }
    }

    LOG_LIMITED_WARNING()
        << "No Redis server is ready for shard=" << shard_ << " slave=" << command->read_only
        << " available_servers=" << available_servers.size() << command->GetLogExtra();
    return false;
}

void ClusterShard::GetConnStats(bool master, ConnStateStatistic& stats) const {
    if (master) {
        if (master_) {
            if (const auto connection = master_->GetConnection(ConnectionKind::kCommand)) {
                stats.Add(connection->GetState());
            }
        }
    } else {
        for (const auto& replica : replicas_) {
            if (const auto connection = replica->GetConnection(ConnectionKind::kCommand)) {
                stats.Add(connection->GetState());
            }
        }
    }
}

void ClusterShard::GetCommandsCounter(bool master, size_t& stats) const {
    if (master) {
        if (master_) {
            stats += master_->GetCommandsCounter();
        }
    } else {
        for (const auto& replica : replicas_) {
            stats += replica->GetCommandsCounter();
        }
    }
}

/// Prioritize first command_control.best_dc_count nearest by ping instances.
/// Leave others to be able to fallback
void ClusterShard::GetNearestServersPing(
    const CommandControl& command_control,
    std::vector<RedisConnectionPtr>& instances,
    ConnectionKind kind
) {
    const CommandControlImpl cc{command_control};
    const auto num_instances = std::min(cc.best_dc_count, instances.size());
    if (num_instances == 0 && num_instances == instances.size()) {
        /// We want to leave all instances
        return;
    }
    std::ranges::partial_sort(
        instances,
        instances.begin() + num_instances,
        [kind](const RedisConnectionPtr& l, const RedisConnectionPtr& r) {
            const auto left = l ? l->GetConnection(kind) : nullptr;
            const auto right = r ? r->GetConnection(kind) : nullptr;
            if (!left || !right) {
                return static_cast<bool>(left);
            }
            return left->GetPingLatency() < right->GetPingLatency();
        }
    );
}

ClusterShard::RedisPtr ClusterShard::GetAvailableServer(ServerId server, bool read_only, ConnectionKind kind) const {
    const auto get = [kind](const RedisConnectionPtr& connection) { return connection->GetConnection(kind); };
    if (!read_only) {
        if (!master_) {
            return {};
        }
        return get(master_);
    }

    if (server.IsAny()) {
        return {};
    }

    if (master_) {
        auto master = get(master_);
        if (master && master->GetServerId() == server) {
            return master;
        }
    }

    for (const auto& replica_connection : replicas_) {
        if (!replica_connection) {
            continue;
        }
        auto replica = get(replica_connection);
        if (replica && replica->GetServerId() == server) {
            return replica;
        }
    }
    const logging::LogExtra log_extra({{"server_id", server.GetId()}});
    LOG_LIMITED_WARNING() << "server_id not found in Redis shard (dead server?)" << log_extra;
    return {};
}

std::vector<ClusterShard::RedisConnectionPtr> ClusterShard::GetAvailableServers(
    const CommandControl& command_control,
    ConnectionKind kind
) const {
    const CommandControlImpl cc{command_control};
    if (!IsNearestServerPing(cc)) {
        /// allow_reads_from_master does not matter here.
        /// We just choose right index in GetStartIndex to avoid choosing master
        /// in first try of read_only requests
        return MakeReadonlyWithMasters();
    }

    if (cc.allow_reads_from_master) {
        auto ret = MakeReadonlyWithMasters();
        ClusterShard::GetNearestServersPing(command_control, ret, kind);
        return ret;
    }

    auto ret = replicas_;
    ClusterShard::GetNearestServersPing(command_control, ret, kind);
    ret.push_back(master_);
    return ret;
}

ClusterShard::RedisPtr ClusterShard::GetInstance(
    const std::vector<RedisConnectionPtr>& instances,
    bool retry,
    size_t start_idx,
    size_t attempt,
    bool is_nearest_ping_server,
    size_t best_dc_count,
    bool consider_ping,
    ConnectionKind kind,
    size_t* pinstance_idx
) {
    RedisPtr ret;
    const auto end =
        (is_nearest_ping_server && attempt == 0 && best_dc_count)
            ? std::min(instances.size(), best_dc_count)
            : instances.size();
    for (size_t i = 0; i < end; ++i) {
        const auto idx = (start_idx + i) % end;
        const auto& cur = instances[idx];
        if (!cur) {
            continue;
        }
        const auto cur_inst = cur->GetConnection(kind);

        if (cur_inst && cur_inst->IsAvailable() && (!retry || cur_inst->CanRetry()) &&
            (!ret || ret->IsDestroying() ||
             (consider_ping && cur_inst->GetRunningCommands() < ret->GetRunningCommands())))
        {
            if (pinstance_idx) {
                *pinstance_idx = idx;
            }
            ret = cur_inst;
        }
    }
    return ret;
}

// If a node is in failed state, we can ignore its connection state because the problem is on the remote side, not with
// our connection.
bool ClusterShard::IsMasterReady(ConnectionKind kind) const { return master_ && master_->IsReady(kind); }

bool ClusterShard::IsReplicaReady(ConnectionKind kind) const {
    return std::ranges::any_of(replicas_, [kind](const auto& replica) { return replica && replica->IsReady(kind); });
}

size_t GetStartIndex(
    const CommandControl& command_control,
    size_t attempt,
    bool is_nearest_ping_server,
    size_t prev_instance_idx,
    size_t current,
    size_t servers_count
) {
    const CommandControlImpl cc{command_control};
    size_t best_dc_count = cc.best_dc_count;
    if (best_dc_count == 0) {
        best_dc_count = std::numeric_limits<size_t>::max();
    }
    const bool first_attempt = (attempt == 0);
    const bool first_try = prev_instance_idx == SentinelImpl::kDefaultPrevInstanceIdx;
    /// For compatibility with non-cluster-autotopology driver:
    /// List of available servers for readonly
    /// requests still contains master. Master is the last server in list.
    /// Reads from master are possible even with allow_reads_from_master=false
    /// in cases when there no available replica (replicas are broken or
    /// master is the only instance in cluster shard).
    servers_count =
        (first_try && first_attempt && !cc.allow_reads_from_master)
            ? std::max<size_t>(servers_count - 1, 1)
            : servers_count;
    if (is_nearest_ping_server) {
        /// start index for nearest replicas:
        /// for first try and attempt - just first instance (nearest).
        /// then try other
        return (attempt +
                (first_try ? (current % std::min<size_t>(best_dc_count, servers_count)) : (prev_instance_idx + 1))) %
               servers_count;
    }

    if (first_try) {
        return (current + attempt) % servers_count;
    }

    return (prev_instance_idx + 1 + attempt) % servers_count;
}

std::vector<ClusterShard::RedisConnectionPtr> ClusterShard::MakeReadonlyWithMasters() const {
    std::vector<RedisConnectionPtr> ret;
    ret.reserve(replicas_.size() + 1);
    ret.insert(ret.end(), replicas_.begin(), replicas_.end());
    ret.push_back(master_);
    return ret;
}

namespace {

ClusterShard::RedisPtr GetRedisIfAvailable(
    const ClusterShard::RedisConnectionPtr& connection,
    const CommandControlImpl& command_control
) {
    if (!connection) {
        return {};
    }

    auto ret = connection->GetConnection(ConnectionKind::kSubscription);

    if (!ret || !ret->IsAvailable() ||
        (!command_control.force_server_id.IsAny() && ret->GetServerId() != command_control.force_server_id))
    {
        return {};
    }

    return ret;
}

template <typename Visitor>
void VisitAvailableSubscriptionNodes(
    const ClusterShard::RedisConnectionPtr& master,
    const std::vector<ClusterShard::RedisConnectionPtr>& replicas,
    bool with_master,
    const CommandControlImpl& cc,
    Visitor visit
) {
    const auto visit_if_available = [&](const ClusterShard::RedisConnectionPtr& holder) {
        if (const auto redis = GetRedisIfAvailable(holder, cc)) {
            visit(holder, redis->GetServerId());
            return !cc.force_server_id.IsAny();
        }
        return false;
    };
    if (with_master && visit_if_available(master)) {
        return;
    }
    for (const auto& replica : replicas) {
        if (visit_if_available(replica)) {
            return;
        }
    }
}

}  // namespace

ClusterShard::ServersWeighted ClusterShard::GetAvailableServersWeighted(
    bool with_master,
    const CommandControl& command_control
) const {
    ServersWeighted weights;
    VisitAvailableSubscriptionNodes(
        master_,
        replicas_,
        with_master,
        CommandControlImpl{command_control},
        [&](const auto&, ServerId id) { weights.emplace(id, 1); }
    );
    return weights;
}

std::optional<ServerId> ClusterShard::GetAvailableSubscriptionMaster() const {
    if (const auto redis = GetRedisIfAvailable(master_, CommandControlImpl{{}})) {
        return redis->GetServerId();
    }
    return std::nullopt;
}

bool ClusterShard::IsSubscriptionServerAvailable(ServerId server) const {
    const auto connection = GetAvailableServer(server, /*read_only=*/true, ConnectionKind::kSubscription);
    return connection && connection->IsAvailable();
}

std::vector<ServerId> ClusterShard::GetAvailableSubscriptionServers() const {
    std::vector<ServerId> servers;
    servers.reserve(replicas_.size() + 1);
    VisitAvailableSubscriptionNodes(
        master_,
        replicas_,
        /*with_master=*/true,
        CommandControlImpl{{}},
        [&](const auto&, ServerId id) { servers.push_back(id); }
    );
    return servers;
}

std::vector<ClusterShard::RedisConnectionPtr> ClusterShard::GetSubscriptionLoadNodes() const {
    std::vector<RedisConnectionPtr> nodes;
    VisitAvailableSubscriptionNodes(
        master_,
        replicas_,
        /*with_master=*/true,
        CommandControlImpl{{}},
        [&](const auto& holder, ServerId) { nodes.push_back(holder); }
    );
    return nodes;
}

}  // namespace storages::redis::impl

USERVER_NAMESPACE_END
