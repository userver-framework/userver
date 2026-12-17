#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <vector>

#include <engine/ev/thread_control.hpp>
#include <userver/storages/redis/base.hpp>

#include <storages/redis/impl/subscription_balancing.hpp>
#include <storages/redis/impl/subscription_statistics.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::redis::impl {

class RedisConnectionHolder;

struct SubscriptionLoadSchedule {
    using Clock = std::chrono::steady_clock;

    struct Due {
        bool poll;
        bool rebalance;
    };

    Clock::time_point next_poll;
    Clock::time_point next_rebalance;

    Clock::time_point NextDeadline() const;

    Due Advance(Clock::time_point now, const SubscriptionBalancingSettings& settings);
};

class SubscriptionLoadMonitor {
public:
    using NodesProvider = std::function<std::vector<std::shared_ptr<const RedisConnectionHolder>>()>;
    using RebalanceCallback = std::function<
        void(const SubscriptionServerLoads&, std::chrono::steady_clock::time_point)>;

    SubscriptionLoadMonitor(
        engine::ev::ThreadControl thread_control,
        SubscriptionBalancingSettings settings,
        NodesProvider nodes_provider,
        RebalanceCallback rebalance_callback = {}
    );
    SubscriptionLoadMonitor(const SubscriptionLoadMonitor&) = delete;
    SubscriptionLoadMonitor(SubscriptionLoadMonitor&&) = delete;
    SubscriptionLoadMonitor& operator=(const SubscriptionLoadMonitor&) = delete;
    SubscriptionLoadMonitor& operator=(SubscriptionLoadMonitor&&) = delete;
    ~SubscriptionLoadMonitor();

    void Stop();

    SubscriptionLoadStatistics GetStatistics() const;

private:
    class State;
    const std::shared_ptr<State> state_;
};

}  // namespace storages::redis::impl

USERVER_NAMESPACE_END
