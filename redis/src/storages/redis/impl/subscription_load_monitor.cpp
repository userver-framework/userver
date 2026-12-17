#include "subscription_load_monitor.hpp"

#include <algorithm>
#include <cstdint>
#include <exception>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <ev.h>

#include <userver/logging/log.hpp>
#include <userver/storages/redis/command_control.hpp>
#include <userver/storages/redis/reply.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/rand.hpp>

#include <storages/redis/impl/command.hpp>
#include <storages/redis/impl/connection_kind.hpp>
#include <storages/redis/impl/redis.hpp>
#include <storages/redis/impl/redis_connection_holder.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::redis::impl {

namespace {

constexpr double kTimerJitter = 0.2;
constexpr std::chrono::milliseconds kInfoTimeout{1000};

std::chrono::milliseconds JitteredInterval(std::chrono::milliseconds interval) {
    return interval +
           std::chrono::milliseconds{static_cast<std::int64_t>(interval.count() * utils::RandRange(kTimerJitter))};
}

SubscriptionLoadSchedule::Clock::time_point DeadlineAfter(
    SubscriptionLoadSchedule::Clock::time_point now,
    std::chrono::milliseconds delay
) {
    using Clock = SubscriptionLoadSchedule::Clock;
    constexpr auto kMaxDelay = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::duration::max());
    if (delay > kMaxDelay || now > Clock::time_point::max() - delay) {
        return Clock::time_point::max();
    }
    return now + delay;
}

}  // namespace

SubscriptionLoadSchedule::Clock::time_point SubscriptionLoadSchedule::NextDeadline() const {
    return std::min(next_poll, next_rebalance);
}

SubscriptionLoadSchedule::Due SubscriptionLoadSchedule::Advance(
    Clock::time_point now,
    const SubscriptionBalancingSettings& settings
) {
    const Due due{now >= next_poll, now >= next_rebalance};
    if (due.poll) {
        next_poll = DeadlineAfter(now, JitteredInterval(settings.load_poll_interval));
    }
    if (due.rebalance) {
        next_rebalance = DeadlineAfter(now, JitteredInterval(settings.rebalance_interval));
    }
    return due;
}

class SubscriptionLoadMonitor::State : public std::enable_shared_from_this<SubscriptionLoadMonitor::State> {
public:
    State(
        engine::ev::ThreadControl thread_control,
        SubscriptionBalancingSettings settings,
        NodesProvider nodes_provider,
        RebalanceCallback rebalance_callback
    )
        : thread_control_(thread_control),
          settings_(settings),
          nodes_provider_(std::move(nodes_provider)),
          rebalance_callback_(std::move(rebalance_callback))
    {}

    State(const State&) = delete;
    State(State&&) = delete;
    State& operator=(const State&) = delete;
    State& operator=(State&&) = delete;

    void Start() {
        thread_control_.RunInEvLoopSyncWithResult([this] {
            timer_.data = this;
            // NOLINTNEXTLINE(cppcoreguidelines-pro-type-cstyle-cast)
            ev_timer_init(&timer_, OnTimer, 0, 0);
            const auto initial_delay = std::chrono::milliseconds{utils::RandRange(settings_.load_poll_interval.count())
            };
            const auto now = std::chrono::steady_clock::now();
            schedule_.next_poll = DeadlineAfter(now, initial_delay);
            schedule_.next_rebalance =
                rebalance_callback_
                    ? DeadlineAfter(now, JitteredInterval(settings_.rebalance_interval))
                    : SubscriptionLoadSchedule::Clock::time_point::max();
            ArmTimer();
        });
    }

    void Stop() {
        thread_control_.RunInEvLoopSyncWithResult([this] {
            stopped_ = true;
            thread_control_.Stop(timer_);
            nodes_.clear();
        });
    }

    SubscriptionLoadStatistics GetStatistics() const {
        return thread_control_.RunInEvLoopSyncWithResult([this] {
            const auto now = std::chrono::steady_clock::now();
            SubscriptionLoadStatistics load;
            load.nodes = nodes_.size();
            load.errors = poll_errors_;
            double total_load = 0;
            for (const auto& [id, node] : nodes_) {
                if (const auto sample = node.estimator.GetSample()) {
                    const auto age = now - sample->timestamp;
                    load.max_age_seconds = std::max(load.max_age_seconds, std::chrono::duration<double>(age).count());
                    const auto connection = GetCommandConnection(node);
                    if (connection && connection->IsAvailable() &&
                        node.command_connection_id == connection->GetServerId() && age <= settings_.load_max_age)
                    {
                        load.min_load = load.valid_nodes ? std::min(load.min_load, sample->load) : sample->load;
                        load.max_load = std::max(load.max_load, sample->load);
                        total_load += sample->load;
                        ++load.valid_nodes;
                    }
                }
            }
            if (load.valid_nodes) {
                load.average_load = total_load / load.valid_nodes;
            }
            return load;
        });
    }

private:
    struct Node {
        Node(const std::shared_ptr<const RedisConnectionHolder>& holder, ServerId id)
            : connection_holder(holder),
              subscription_id(id)
        {}

        const std::weak_ptr<const RedisConnectionHolder> connection_holder;
        const ServerId subscription_id;
        std::optional<ServerId> command_connection_id;
        SubscriptionLoadEstimator estimator;
        std::optional<std::uint64_t> pending_poll;
    };

    static std::shared_ptr<Redis> GetCommandConnection(const Node& node) {
        const auto holder = node.connection_holder.lock();
        if (!holder) {
            return {};
        }
        const auto subscription = holder->GetConnection(ConnectionKind::kSubscription);
        if (!subscription || !subscription->IsAvailable() || subscription->GetServerId() != node.subscription_id) {
            return {};
        }
        return holder->GetConnection(ConnectionKind::kCommand);
    }

    static void OnTimer(struct ev_loop*, ev_timer* timer, int) noexcept {
        auto& state = *static_cast<State*>(timer->data);
        try {
            state.Tick();
        } catch (const std::exception& ex) {
            LOG_LIMITED_WARNING() << "Redis subscription load monitoring failed: " << ex;
        }
        if (!state.stopped_) {
            state.ArmTimer();
        }
    }

    void ArmTimer() {
        const auto delay = schedule_.NextDeadline() - std::chrono::steady_clock::now();
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-cstyle-cast)
        ev_timer_set(&timer_, std::max(0.0, ToEvDuration(delay)), 0);
        thread_control_.Start(timer_);
    }

    void OnReply(
        ServerId subscription_id,
        std::uint64_t poll_id,
        std::chrono::steady_clock::time_point received_at,
        const Reply& reply
    ) {
        const auto it = nodes_.find(subscription_id);
        if (stopped_ || it == nodes_.end() || it->second.pending_poll != poll_id) {
            return;
        }
        auto& node = it->second;
        const auto connection = GetCommandConnection(node);
        if (!connection || connection->GetServerId() != node.command_connection_id) {
            return;
        }
        node.pending_poll.reset();
        if (!reply.IsOk() || !reply.data.IsString() ||
            !node.estimator.Update(reply.data.GetString(), settings_.strategy, received_at, settings_.load_max_age))
        {
            node.estimator.Reset();
            ++poll_errors_;
            if (reply.IsOk()) {
                LOG_LIMITED_WARNING() << "Cannot parse Redis subscription load from " << connection->GetServerHost();
            }
        }
    }

    void Poll(Node& node, Redis& connection) {
        if (!connection.IsAvailable() || node.pending_poll) {
            return;
        }
        const auto poll_id = ++last_poll_id_;
        const auto timeout = std::min(kInfoTimeout, settings_.load_poll_interval);
        CommandControl control{timeout, timeout, 1};
        control.account_in_statistics = false;
        const auto* section = settings_.strategy == SubscriptionBalancingStrategy::kByCpuLoad ? "CPU" : "STATS";
        auto command = PrepareCommand(
            CmdArgs{"INFO", section},
            [weak_state = weak_from_this(), id = node.subscription_id, poll_id](const CommandPtr&, ReplyPtr reply) {
                if (const auto state = weak_state.lock()) {
                    const auto received_at = std::chrono::steady_clock::now();
                    state->thread_control_
                        .RunInEvLoopAsync([weak_state, id, poll_id, received_at, reply = std::move(reply)] {
                            if (const auto state = weak_state.lock()) {
                                state->OnReply(id, poll_id, received_at, *reply);
                            }
                        });
                }
            },
            control
        );
        command->account_in_retry_budget = false;
        if (connection.AsyncCommand(command)) {
            node.pending_poll = poll_id;
        } else {
            node.estimator.Reset();
            ++poll_errors_;
        }
    }

    void Tick() {
        UASSERT(thread_control_.IsCurrentThread());
        const auto due = schedule_.Advance(std::chrono::steady_clock::now(), settings_);
        if (!due.poll && !due.rebalance) {
            return;
        }
        const auto node_holders = nodes_provider_();
        std::unordered_set<ServerId, ServerIdHasher> present;
        SubscriptionServerLoads loads;
        for (const auto& holder : node_holders) {
            if (!holder) {
                continue;
            }
            const auto subscription = holder->GetConnection(ConnectionKind::kSubscription);
            if (!subscription || !subscription->IsAvailable()) {
                continue;
            }
            const auto id = subscription->GetServerId();
            if (!present.insert(id).second) {
                continue;
            }
            auto& node = nodes_.try_emplace(id, holder, id).first->second;
            const auto connection = GetCommandConnection(node);
            if (!connection) {
                node.estimator.Reset();
                node.pending_poll.reset();
                node.command_connection_id.reset();
                continue;
            }
            if (node.command_connection_id != connection->GetServerId()) {
                node.command_connection_id = connection->GetServerId();
                node.estimator.Reset();
                node.pending_poll.reset();
            }
            if (due.rebalance && connection->IsAvailable()) {
                if (const auto sample = node.estimator.GetSample()) {
                    loads.emplace(id, *sample);
                }
            }
            if (due.poll) {
                Poll(node, *connection);
            }
        }
        std::erase_if(nodes_, [&present](const auto& entry) { return !present.contains(entry.first); });
        if (due.rebalance) {
            rebalance_callback_(loads, std::chrono::steady_clock::now());
        }
    }

    mutable engine::ev::ThreadControl thread_control_;
    const SubscriptionBalancingSettings settings_;
    const NodesProvider nodes_provider_;
    const RebalanceCallback rebalance_callback_;
    ev_timer timer_{};
    bool stopped_{false};
    SubscriptionLoadSchedule schedule_{};
    std::uint64_t poll_errors_{0};
    std::uint64_t last_poll_id_{0};
    std::unordered_map<ServerId, Node, ServerIdHasher> nodes_;
};

SubscriptionLoadMonitor::SubscriptionLoadMonitor(
    engine::ev::ThreadControl thread_control,
    SubscriptionBalancingSettings settings,
    NodesProvider nodes_provider,
    RebalanceCallback rebalance_callback
)
    : state_(std::make_shared<State>(thread_control, settings, std::move(nodes_provider), std::move(rebalance_callback))
      )
{
    state_->Start();
}

SubscriptionLoadMonitor::~SubscriptionLoadMonitor() { Stop(); }

void SubscriptionLoadMonitor::Stop() { state_->Stop(); }

SubscriptionLoadStatistics SubscriptionLoadMonitor::GetStatistics() const { return state_->GetStatistics(); }

}  // namespace storages::redis::impl

USERVER_NAMESPACE_END
