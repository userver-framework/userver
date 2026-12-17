#include "sentinel_impl.hpp"

#include <algorithm>
#include <atomic>

#include <fmt/format.h>
#include <boost/container_hash/hash.hpp>

#include <userver/concurrent/variable.hpp>
#include <userver/logging/log.hpp>
#include <userver/rcu/rcu.hpp>
#include <userver/server/request/task_inherited_data.hpp>
#include <userver/storages/redis/exception.hpp>
#include <userver/storages/redis/redis_config.hpp>
#include <userver/storages/redis/redis_state.hpp>
#include <userver/storages/redis/reply.hpp>

#include <engine/ev/watcher.hpp>
#include <engine/ev/watcher/async_watcher.hpp>
#include <engine/ev/watcher/periodic_watcher.hpp>
#include <storages/redis/impl/cluster_topology.hpp>
#include <storages/redis/impl/cluster_topology_holder.hpp>
#include <storages/redis/impl/keyshard.hpp>
#include <storages/redis/impl/redis_connection_holder.hpp>
#include <storages/redis/impl/sentinel.hpp>
#include <storages/redis/impl/sentinel_topology_holder.hpp>
#include <storages/redis/impl/standalone_topology_holder.hpp>
#include <storages/redis/impl/topology_holder_base.hpp>

#include "command_control_impl.hpp"
#include "retry_policy.hpp"

USERVER_NAMESPACE_BEGIN

// https://github.com/boostorg/signals2/issues/59
// NOLINTBEGIN(clang-analyzer-cplusplus.NewDelete)

namespace storages::redis::impl {

namespace {

std::optional<std::chrono::milliseconds> GetDeadlineTimeLeft() {
    if (!engine::current_task::IsTaskProcessorThread()) {
        return std::nullopt;
    }

    const auto inherited_deadline = server::request::GetTaskInheritedDeadline();
    if (!inherited_deadline.IsReachable()) {
        return std::nullopt;
    }

    const auto
        inherited_timeout = std::chrono::duration_cast<std::chrono::milliseconds>(inherited_deadline.TimeLeftApprox());
    return inherited_timeout;
}

enum class DeadlineAdjustResult : std::uint8_t {
    /// No inherited deadline and deadline not yet expired — command proceeds.
    kNotAdjusted,
    /// Deadline was capped by inherited deadline
    kAdjusted,
    /// Inherited deadline was already expired — command must be rejected.
    kExpired,
};

// AdjustDeadline must live here in SentinelImpl rather than in Request because
// SentinelImpl::AsyncCommand is the single dispatch point for ALL commands —
// including those issued by subscribe_sentinel, cluster_topology_holder,
// cluster_slots_query, cluster_shards_query, and sentinel_query, which bypass
// Request entirely. Moving the capping to Request would leave those paths
// uncapped.
DeadlineAdjustResult AdjustDeadline(const SentinelImpl::SentinelCommand& scommand) {
    const auto inherited_deadline = GetDeadlineTimeLeft();
    if (!inherited_deadline) {
        return DeadlineAdjustResult::kNotAdjusted;
    }

    if (*inherited_deadline <= std::chrono::seconds{0}) {
        return DeadlineAdjustResult::kExpired;
    }

    auto& cc = scommand.command->control;
    const bool timeout_single_capped = !cc.timeout_single || *cc.timeout_single > *inherited_deadline;
    const bool timeout_all_capped = !cc.timeout_all || *cc.timeout_all > *inherited_deadline;
    if (timeout_single_capped) {
        cc.timeout_single = *inherited_deadline;
    }
    if (timeout_all_capped) {
        cc.timeout_all = *inherited_deadline;
    }

    if (timeout_single_capped || timeout_all_capped) {
        return DeadlineAdjustResult::kAdjusted;
    }

    return DeadlineAdjustResult::kNotAdjusted;
}

std::string ParseMovedShard(const std::string& err_string) {
    static const auto kUnknownShard = std::string("");
    size_t pos = err_string.find(' ');  // skip "MOVED" or "ASK"
    if (pos == std::string::npos) {
        return kUnknownShard;
    }
    pos = err_string.find(' ', pos + 1);  // skip hash_slot
    if (pos == std::string::npos) {
        return kUnknownShard;
    }
    pos++;
    size_t end = err_string.find(' ', pos);
    if (end == std::string::npos) {
        end = err_string.size();
    }
    const size_t colon_pos = err_string.rfind(':', end);
    int port = 0;
    try {
        port = std::stoi(err_string.substr(colon_pos + 1, end - (colon_pos + 1)));
    } catch (const std::exception& ex) {
        LOG_WARNING() << "exception in " << __func__ << "(\"" << err_string << "\") " << ex.what();
        return kUnknownShard;
    }
    return err_string.substr(pos, colon_pos - pos) + ":" + std::to_string(port);
}

struct CommandSpecialPrinter {
    const CommandPtr& command;
};

logging::LogHelper& operator<<(logging::LogHelper& os, CommandSpecialPrinter v) {
    const auto& command = v.command;

    if (command->args.GetCommandCount() == 1 || command->invoke_counter + 1 >= command->args.GetCommandCount()) {
        os << command->args;
    } else if (command->invoke_counter < command->args.GetCommandCount()) {
        os << fmt::format(
            "subrequest idx={}, cmd={}",
            command->invoke_counter,
            command->args.GetCommandName(command->invoke_counter)
        );
    }

    return os;
}

bool TrySubscribe(const ClusterTopology& topology, const CommandPtr& command) {
    const auto target = command->control.force_server_id.value_or(ServerId{});
    const auto try_shard = [&](std::size_t shard) {
        const auto& owner = topology.GetClusterShardByIndex(shard);
        if (command->read_only) {
            return owner.AsyncCommand(command);
        }
        const auto master = owner.GetAvailableSubscriptionMaster();
        return master && (target.IsAny() || *master == target) && owner.AsyncCommand(command);
    };

    // Queued commands can outlive the slot map used when they were submitted.
    if (command->GetName() == "ssubscribe") {
        return try_shard(topology.GetShardIndexBySlot(HashSlot(command->args.GetCommandAndChannel().channel)));
    }
    if (!target.IsAny()) {
        // The address only narrows the search. The connection must still match the exact ServerId.
        const auto shard = topology.GetShardByHostPort(target.GetDescription());
        return shard && try_shard(*shard);
    }
    if (command->read_only) {
        return try_shard(ClusterTopology::kUnknownShard);
    }
    // The cluster-wide shard designates just one master. A fresh SUBSCRIBE or
    // PSUBSCRIBE can use any available master, including after a disconnect.
    for (std::size_t shard = 0; shard < topology.GetShardsCount(); ++shard) {
        if (try_shard(shard)) {
            return true;
        }
    }
    return false;
}

void InvokeCommand(CommandPtr command, ReplyPtr&& reply, const logging::LogExtra& log_extra) {
    UASSERT(reply);
    UASSERT(command);

    if (reply->server_id.IsAny()) {
        reply->server_id = CommandControlImpl{command->control}.force_server_id;
    }
    LOG_DEBUG()
        << log_extra << "redis_request( " << CommandSpecialPrinter{command}
        << " ):" << (reply->status == ReplyStatus::kOk ? '+' : '-') << ":" << reply->time * 1000.0
        << " cc: " << command->control.ToString() << command->GetLogExtra();
    ++command->invoke_counter;
    try {
        command->callback(command, reply);
    } catch (const std::exception& ex) {
        UASSERT(!engine::current_task::IsTaskProcessorThread());
        LOG_WARNING()
            << log_extra << "exception in command->callback, cmd=" << reply->cmd << " " << ex << command->GetLogExtra();
    } catch (...) {
        UASSERT(!engine::current_task::IsTaskProcessorThread());
        LOG_WARNING() << log_extra << "exception in command->callback, cmd=" << reply->cmd << command->GetLogExtra();
    }
}

}  // namespace

void SentinelImpl::ProcessWaitingCommands() {
    std::vector<SentinelCommand> waiting_commands;
    SentinelCommand command;
    while (commands_consumer_.PopNoblock(command)) {
        waiting_commands.push_back(std::move(command));
    }
    if (!waiting_commands.empty()) {
        LOG_INFO()
            << log_extra_ << "ProcessWaitingCommands client=" << client_name_
            << " waiting_commands.size()=" << waiting_commands.size();
    }

    const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    for (const SentinelCommand& scommand : waiting_commands) {
        const auto& command = scommand.command;
        const CommandControlImpl cc{command->control};
        if (scommand.start + cc.timeout_all < now) {
            for (const auto& args : command->args) {
                auto reply = std::make_shared<Reply>(
                    args.GetCommandName(),
                    ReplyData::CreateError("Command in the send queue timed out"),
                    ReplyStatus::kTimeoutError
                );
                statistics_internal_.redis_not_ready++;
                InvokeCommand(command, std::move(reply), log_extra_);
            }
        } else {
            AsyncCommand(scommand, kDefaultPrevInstanceIdx);
        }
    }
}

void SentinelImpl::ProcessWaitingCommandsOnStop() {
    std::vector<SentinelCommand> waiting_commands;
    SentinelCommand command;
    while (commands_consumer_.PopNoblock(command)) {
        waiting_commands.push_back(std::move(command));
    }

    for (const SentinelCommand& scommand : waiting_commands) {
        const auto& command = scommand.command;
        for (const auto& args : command->args) {
            auto reply = std::make_shared<Reply>(
                args.GetCommandName(),
                ReplyData::CreateError("Stopping, killing commands remaining in send queue"),
                ReplyStatus::kTimeoutError
            );
            statistics_internal_.redis_not_ready++;
            InvokeCommand(command, std::move(reply), log_extra_);
        }
    }
}

SentinelImpl::SentinelImpl(
    const engine::ev::ThreadControl& sentinel_thread_control,
    const std::shared_ptr<engine::ev::ThreadPool>& redis_thread_pool,
    Sentinel& sentinel,
    const std::vector<std::string>& shards,
    const std::vector<ConnectionInfo>& conns,
    std::string shard_group_name,
    const Credentials& credentials,
    ConnectionSecurity connection_security,
    SentinelStaticConfig creation_config,
    dynamic_config::Source dynamic_config_source,
    std::size_t database_index
)
    : sentinel_obj_(sentinel),
      ev_thread_(sentinel_thread_control),
      commands_queue_(CommandQueue::Create()),
      commands_producer_(commands_queue_->GetMultiProducer()),
      commands_consumer_(commands_queue_->GetConsumer()),
      process_waiting_commands_timer_(std::make_unique<engine::ev::PeriodicWatcher>(
          ev_thread_,
          [this] { ProcessWaitingCommands(); },
          kSentinelGetHostsCheckInterval
      )),
      key_shard_factory_(std::move(creation_config.key_shard_factory)),
      balance_subscriptions_by_load_(
          key_shard_factory_.GetShardingStrategy() == ShardingStrategy::kRedisCluster &&
          creation_config.subscription_balancing.strategy != SubscriptionBalancingStrategy::kNone
      ),
      key_shard_(key_shard_factory_(shards.size())),
      shard_group_name_(std::move(shard_group_name)),
      conns_(conns),
      redis_thread_pool_(redis_thread_pool),
      client_name_(std::move(creation_config.client_name)),
      dynamic_config_source_(std::move(dynamic_config_source)),
      database_index_(database_index)
{
    log_extra_.Extend("shard_group_name", shard_group_name_);

    const auto connection_mode =
        creation_config.connection_mode == ConnectionMode::kSubscriptions &&
                creation_config.subscription_balancing.strategy != SubscriptionBalancingStrategy::kNone
            ? ConnectionMode::kCommandsAndSubscriptions
            : creation_config.connection_mode;
    const auto topology_update_method = creation_config.topology_update_method;
    const auto& key_shard_type = key_shard_factory_.GetShardingStrategy();
    topology_holder_ = [&]() -> std::unique_ptr<TopologyHolderBase> {
        if (key_shard_type == ShardingStrategy::kRedisCluster) {
            return std::make_unique<ClusterTopologyHolder>(
                ev_thread_,
                redis_thread_pool,
                shard_group_name_,
                credentials,
                conns,
                connection_security,
                topology_update_method,
                creation_config.required_mode == storages::redis::WaitConnectedMode::kNoWait
                    ? Hysteresis::Config()
                    : Hysteresis::Config{.consecutive_failures = 3, .consecutive_ok = 5},
                creation_config.max_disconnect_time,
                connection_mode,
                creation_config.subscription_balancing.strategy
            );
        } else if (key_shard_type == ShardingStrategy::kRedisStandalone) {
            LOG_DEBUG() << log_extra_ << "Construct Standalone topology holder";
            UASSERT_MSG(conns.size() == 1, "In standalone mode we expect exactly one redis node to connect!");
            // TODO: TAXICOMMON-10376 experiment with providing kClusterDatabaseIndex other than 0 for standalone mode
            return std::make_unique<StandaloneTopologyHolder>(
                ev_thread_,
                redis_thread_pool,
                shard_group_name_,
                credentials,
                database_index_,
                conns.front(),
                connection_mode
            );
        }

        if (creation_config.refresh_topology_on_primary_unavailable) {
            const utils::TokenBucket::RefillPolicy policy{.amount = 1, .interval = std::chrono::milliseconds(250)};
            topology_refresh_limit_.emplace(1, policy);
        }

        return std::make_unique<SentinelTopologyHolder>(
            ev_thread_,
            redis_thread_pool,
            shard_group_name_,
            credentials,
            database_index_,
            shards,
            conns,
            connection_security,
            creation_config.max_disconnect_time,
            connection_mode
        );
    }();
}

SentinelImpl::~SentinelImpl() {
    delete_started_ = true;
    Stop();
    topology_holder_.reset();
}

rcu::ReadablePtr<ClusterTopology, rcu::ExclusiveRcuTraits> SentinelImpl::GetTopology() const {
    return topology_holder_->GetTopology();
}

std::unordered_map<ServerId, size_t, ServerIdHasher> SentinelImpl::GetAvailableServersWeighted(
    size_t /*shard_idx*/,
    bool with_master,
    const CommandControl& cc
) const {
    auto topology = topology_holder_->GetTopology();
    /// Method used only in Subscribe. When using cluster mode every node
    /// can listen messages from any node. So ignore concrete shard and use
    /// kUnknown to get all of cluster nodes.
    return topology->GetAvailableServersWeighted(kUnknownShard, with_master, cc);
}

void SentinelImpl::WaitConnectedDebug(bool allow_empty_slaves, ConnectionKind kind) {
    const auto mode = allow_empty_slaves ? WaitConnectedMode::kMaster : WaitConnectedMode::kMasterAndSlave;

    const auto config = dynamic_config_source_.GetSnapshot();
    const auto& wait_settings = config[storages::redis::kConfig].redis_wait_connected;
    const RedisWaitConnected wait_connected{mode, /*throw_on_fail=*/true, wait_settings.timeout};
    WaitConnectedOnce(wait_connected, kind);
}

void SentinelImpl::WaitConnectedOnce(RedisWaitConnected wait_connected, ConnectionKind kind) {
    auto deadline = engine::Deadline::FromDuration(wait_connected.timeout);
    if (!topology_holder_->WaitReadyOnce(deadline, wait_connected.mode, kind)) {
        auto topology = topology_holder_->GetTopology();
        const std::string msg = fmt::format(
            "Failed to init cluster slots for redis, shard_group_name={} in {} "
            "ms, mode={}. {} {}",
            shard_group_name_,
            wait_connected.timeout.count(),
            ToString(wait_connected.mode),
            topology_holder_->GetReadinessInfo(kind),
            topology->GetReadinessInfo(kind)
        );
        if (wait_connected.throw_on_fail) {
            throw ClientNotConnectedException(msg);
        } else {
            LOG_WARNING() << log_extra_ << msg << ", starting with not ready Redis client";
        }
    }
}

bool SentinelImpl::IsReady(const HealthCheckParams& params, ConnectionKind kind) const {
    return topology_holder_->IsReady(params, kind);
}

void SentinelImpl::ForceUpdateHosts() { topology_holder_->SendUpdateClusterTopology(); }

void SentinelImpl::Init() {
    topology_holder_->GetSignalNodeStateChanged()
        .connect([this](std::string host_port, ConnectionKind kind, Redis::State /*state*/) {
            if (kind != ConnectionKind::kSubscription) {
                return;
            }
            const auto topology = topology_holder_->GetTopology();
            const auto shard_opt = topology->GetShardByHostPort(host_port);
            if (!shard_opt) {
                // changed state of node not used in cluster (e.g. no slots assigned)
                return;
            }

            sentinel_obj_.NotifyInstancesChanged(*shard_opt);
        });

    topology_holder_->GetSignalTopologyChanged().connect([this](size_t shards_count) {
        sentinel_obj_.NotifyTopologyChanged(shards_count);
    });

    topology_holder_->Init();
}

void SentinelImpl::AsyncCommand(const SentinelCommand& scommand, size_t prev_instance_idx) {
    const auto deadline_adjust_result = AdjustDeadline(scommand);
    if (deadline_adjust_result == DeadlineAdjustResult::kExpired) {
        server::request::MarkTaskInheritedDeadlineExpired();
        auto reply = std::make_shared<
            Reply>("", ReplyData::CreateError("Deadline propagation"), ReplyStatus::kTimeoutError);
        InvokeCommand(scommand.command, std::move(reply), log_extra_);
        return;
    }

    const CommandPtr command = scommand.command;
    const size_t shard = scommand.shard;
    const bool targeted_unsubscribe = balance_subscriptions_by_load_ && command->IsTargetedUnsubscribe();
    const bool master = scommand.master && !targeted_unsubscribe;
    const auto start = scommand.start;
    const auto counter = command->counter;
    const CommandPtr command_check_errors(PrepareCommand(
        std::move(command->args),
        [this,
         shard,
         master,
         start,
         counter,
         command,
         deadline_adjust_result](const CommandPtr& ccommand, ReplyPtr reply) {
            if (counter != command->counter) {
                return;
            }
            UASSERT(reply);

            const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();

            // The FSM must see disconnects before retrying on another connection.
            // A transport retry or redirect would reuse the old subscription request ID.
            const bool subscription =
                balance_subscriptions_by_load_ && ccommand->args.GetCommandCount() == 1 &&
                ccommand->args.begin()->IsSubscribesCommand();
            const bool error_ask = !subscription && reply->data.IsErrorAsk();
            const bool error_moved =
                !subscription &&
                reply->data.IsErrorMoved()
                // *SUBSCRIBE commands have logic in FSM, those commands do not expect retries on move.
                // The behavior is tested in redis/functional_tests/cluster_auto_topology_pubsub/tests
                && ccommand->args.GetCommandCount() == 1 && !ccommand->args.begin()->IsSubscribeCommand();

            if (error_moved) {
                LOG_DEBUG()
                    << log_extra_ << "MOVED c.instance_idx:" << ccommand->instance_idx << " shard: " << shard
                    << " movedto:" << ParseMovedShard(reply->data.GetError()) << " args:" << ccommand->args;
                this->topology_holder_->SendUpdateClusterTopology();
            }

            if (topology_refresh_limit_ && master && reply->IsReadonlyError()) {
                RequestSentinelTopologyUpdate();
            }

            const bool retry_to_master =
                !master && reply->data.IsNil() && command->control.force_retries_to_master_on_nil_reply;
            const auto retry_outcome = ClassifyReplyForRetry(*reply);
            const bool retry =
                (retry_to_master || retry_outcome == RetryOutcome::kRetryable || error_ask || error_moved) &&
                !delete_started_;

            std::shared_ptr<Redis> moved_to_instance;
            if (!subscription && retry) {
                const CommandControlImpl cc{command->control};
                const size_t new_shard = shard;
                size_t retries_left = cc.max_retries - 1;
                if (error_ask || error_moved) {
                    LOG_DEBUG()
                        << log_extra_ << "Got error '" << reply->data.GetError() << "' reply, cmd=" << reply->cmd
                        << ", server=" << reply->server_id.GetDescription();
                    const auto& host_port = ParseMovedShard(reply->data.GetError());
                    command->counter++;
                    if (!command->redirected || (error_ask && !command->asking)) {
                        ++retries_left;
                    }
                    const auto kind =
                        ccommand->args.GetCommandCount() == 1 && ccommand->args.begin()->IsSubscribesCommand()
                            ? ConnectionKind::kSubscription
                            : ConnectionKind::kCommand;
                    moved_to_instance = topology_holder_->GetRedisInstance(host_port, kind);
                    if (!moved_to_instance) {
                        LOG_WARNING() << log_extra_ << "moved to unknown host " << host_port;
                        /// Can we do something else?? We don't have client for this
                        /// redis instance
                        return;
                    }
                }
                const std::chrono::steady_clock::time_point until = start + cc.timeout_all;
                if (now < until && retries_left > 0) {
                    const auto timeout_all = std::chrono::duration_cast<std::chrono::milliseconds>(until - now);
                    command->control.timeout_single = std::min(cc.timeout_single, timeout_all);
                    command->control.max_retries = retries_left;

                    auto new_command = PrepareCommand(
                        ccommand->args.Clone(),
                        [command](const CommandPtr& cmd, ReplyPtr reply) {
                            if (command->callback) {
                                command->callback(cmd, std::move(reply));
                            }
                        },
                        command->control,
                        command->counter + 1,
                        command->asking || error_ask,
                        0,
                        error_ask || error_moved
                    );
                    new_command->log_extra = std::move(command->log_extra);
                    if (moved_to_instance) {
                        if (moved_to_instance->AsyncCommand(new_command)) {
                            return;
                        }
                        command->log_extra = std::move(new_command->log_extra);
                    } else {
                        AsyncCommand(
                            SentinelCommand(
                                new_command,
                                master || retry_to_master || (error_moved && shard == new_shard),
                                new_shard,
                                start
                            ),
                            ccommand->instance_idx
                        );
                        return;
                    }
                }
            }

            const std::chrono::duration<double> time = now - start;
            reply->time = time.count();
            command->args = std::move(ccommand->args);
            // NOTE: We cannot call MarkTaskInheritedDeadlineExpired() here because
            // this callback is invoked from the redis ev-thread, not from a coroutine.
            // kTaskInheritedData is a TaskInheritedVariable bound to the current coroutine,
            // so GetOptional() returns nullptr in the ev-thread and the call would be a no-op.
            // The deadline signal is set in Request::Get() instead, which runs in the user's coroutine.
            if (deadline_adjust_result == DeadlineAdjustResult::kAdjusted) {
                reply->deadline_propagation_meta.SetDeadlinePropagationCapped(utils::impl::InternalTag{});
            }
            InvokeCommand(command, std::move(reply), log_extra_);
            ccommand->args = std::move(command->args);
        },
        command->control,
        command->counter,
        command->asking,
        prev_instance_idx,
        false,
        !master
    ));

    if (targeted_unsubscribe) {
        // The original connection can outlive its shard's position in the topology.
        const auto server_id = *command->control.force_server_id;
        const auto
            connection = topology_holder_->GetRedisInstance(server_id.GetDescription(), ConnectionKind::kSubscription);
        if (connection && connection->GetServerId() == server_id && connection->AsyncCommand(command_check_errors)) {
            return;
        }
    }
    const auto topology = topology_holder_->GetTopology();
    const bool subscription =
        balance_subscriptions_by_load_ && command_check_errors->args.GetCommandCount() == 1 &&
        command_check_errors->args.begin()->IsSubscribeCommand();
    const bool sent =
        subscription
            ? TrySubscribe(*topology, command_check_errors)
            : topology->GetClusterShardByIndex(shard).AsyncCommand(command_check_errors);
    if (!sent) {
        if (topology_refresh_limit_ && master) {
            RequestSentinelTopologyUpdate();
        }

        scommand.command->args = std::move(command_check_errors->args);
        AsyncCommandFailed(scommand);
        return;
    }
}

void SentinelImpl::RequestSentinelTopologyUpdate() {
    if (!delete_started_ && topology_refresh_limit_->Obtain()) {
        // The holder may drop this request if a refresh is already in progress.
        // Periodic polling still runs.
        topology_holder_->SendUpdateClusterTopology();
    }
}

size_t SentinelImpl::ShardByKey(const std::string& key) const {
    // TODO: Move this branches inside topologies.
    if (key_shard_) {
        // sentinel/standalone branch
        const auto shard = key_shard_->ShardByKey(key);
        LOG_TRACE() << log_extra_ << "key=" << key << " shard=" << shard;
        return shard;
    }

    // cluster branch
    const auto slot = HashSlot(key);
    const auto ptr = topology_holder_->GetTopology();
    return ptr->GetShardIndexBySlot(slot);
}

void SentinelImpl::Start() {
    Init();
    LOG_DEBUG() << log_extra_ << "Created ClusterSentinelImpl";

    topology_holder_->Start();
    process_waiting_commands_timer_->Start();
}

void SentinelImpl::AsyncCommandFailed(const SentinelCommand& scommand) {
    // Run command callbacks from redis thread only.
    // It prevents recursive mutex locking in subscription_storage.
    EnqueueCommand(scommand);
}

void SentinelImpl::Stop() {
    UASSERT(engine::current_task::IsTaskProcessorThread());
    if (!StartClosingCommandQueue()) {
        return;
    }
    ev_thread_.RunInEvLoopSyncWithResult([this] {
        WaitForCommandProducers();
        topology_holder_->Stop();
        process_waiting_commands_timer_->Stop();
        ProcessWaitingCommandsOnStop();
    });
}

void SentinelImpl::SetCommandsBufferingSettings(CommandsBufferingSettings commands_buffering_settings) {
    ev_thread_.RunInEvLoopAsync([this, commands_buffering_settings] {
        if (topology_holder_) {
            topology_holder_->SetCommandsBufferingSettings(commands_buffering_settings);
        }
    });
}

void SentinelImpl::SetReplicationMonitoringSettings(const ReplicationMonitoringSettings& monitoring_settings) {
    ev_thread_.RunInEvLoopAsync([this, monitoring_settings] {
        if (topology_holder_) {
            topology_holder_->SetReplicationMonitoringSettings(monitoring_settings);
        }
    });
}

void SentinelImpl::SetRetryBudgetSettings(const utils::RetryBudgetSettings& settings) {
    ev_thread_.RunInEvLoopAsync([this, settings] {
        if (topology_holder_) {
            topology_holder_->SetRetryBudgetSettings(settings);
        }
    });
}

std::unique_ptr<SentinelStatistics> SentinelImpl::GetStatistics(const MetricsSettings& settings) const {
    if (!topology_holder_) {
        return std::make_unique<SentinelStatistics>(settings, SentinelStatisticsInternal{});
    }

    auto stats = std::make_unique<SentinelStatistics>(settings, statistics_internal_);
    topology_holder_->GetStatistics(*stats, settings);
    return stats;
}

bool SentinelImpl::StartClosingCommandQueue() {
    delete_started_ = true;
    return command_admission_.Close();
}

void SentinelImpl::WaitForCommandProducers() const noexcept {
    UASSERT(ev_thread_.IsCurrentThread());
    command_admission_.WaitForNoActivePermits();
}

bool SentinelImpl::EnqueueCommand(SentinelCommand command) {
    auto admission_permit = command_admission_.TryAcquire();
    if (!admission_permit) {
        return false;
    }
    return commands_producer_.PushNoblock(std::move(command));
}

size_t SentinelImpl::ShardsCount() const {
    const auto ptr = topology_holder_->GetTopology();
    return ptr->GetShardsCount();
}

size_t SentinelImpl::GetClusterSlotsCalledCounter() { return ClusterTopologyHolder::GetClusterSlotsCalledCounter(); }

void SentinelImpl::SetConnectionInfo(const std::vector<ConnectionInfoInt>& info_array) {
    ev_thread_.RunInEvLoopAsync([this, info_array] { topology_holder_->SetConnectionInfo(info_array); });
}

void SentinelImpl::UpdateCredentials(const Credentials& credentials) {
    ev_thread_.RunInEvLoopAsync([this, credentials] { topology_holder_->UpdateCredentials(credentials); });
}

PublishSettings SentinelImpl::GetPublishSettings() {
    if (key_shard_factory_.IsClusterStrategy()) {
        return PublishSettings{kUnknownShard, false, CommandControl::Strategy::kEveryDc};
    } else {
        return PublishSettings{++publish_shard_ % ShardsCount(), true, CommandControl::Strategy::kDefault};
    }
}

}  // namespace storages::redis::impl

// NOLINTEND(clang-analyzer-cplusplus.NewDelete)

USERVER_NAMESPACE_END
