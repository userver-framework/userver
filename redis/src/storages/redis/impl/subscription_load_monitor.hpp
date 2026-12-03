#pragma once

#include <functional>
#include <memory>
#include <vector>

#include <engine/ev/thread_control.hpp>

#include <storages/redis/impl/subscription_balancing.hpp>
#include <storages/redis/impl/subscription_statistics.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::redis::impl {

class RedisConnectionHolder;

class SubscriptionLoadMonitor {
public:
    using NodesProvider = std::function<std::vector<std::shared_ptr<const RedisConnectionHolder>>()>;

    SubscriptionLoadMonitor(
        engine::ev::ThreadControl thread_control,
        SubscriptionBalancingSettings settings,
        NodesProvider nodes_provider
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
