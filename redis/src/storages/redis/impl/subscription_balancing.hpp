#pragma once

#include <chrono>
#include <cstddef>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <userver/formats/parse/to.hpp>
#include <userver/storages/redis/base.hpp>
#include <userver/utils/function_ref.hpp>
#include <userver/utils/rand.hpp>
#include <userver/yaml_config/yaml_config.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::redis::impl {

enum class SubscriptionBalancingStrategy { kNone, kByCpuLoad, kByNetLoad };
enum class SubscriptionBalancingMetricsLevel { kOff, kBasic, kFull };

struct SubscriptionBalancingSettings {
    SubscriptionBalancingStrategy strategy{SubscriptionBalancingStrategy::kNone};
    SubscriptionBalancingMetricsLevel metrics_level{SubscriptionBalancingMetricsLevel::kBasic};
    std::chrono::milliseconds load_poll_interval{5000};
    std::chrono::milliseconds rebalance_interval{30000};
    std::chrono::milliseconds load_max_age{15000};
    double min_load{0};
    double deviation_threshold_percent{10};
    double target_load_deviation_percent{2};
    std::chrono::milliseconds release_timeout{1200000};
    double migration_probability{0.5};
    std::size_t max_migrations_per_cycle{300};
    double migration_limit_half_excess_percent{150};
    double migration_probability_half_excess_percent{150};
};

SubscriptionBalancingSettings
Parse(const yaml_config::YamlConfig& value, formats::parse::To<SubscriptionBalancingSettings>);

struct SubscriptionLoadSample {
    double load;
    std::chrono::steady_clock::time_point timestamp;
};

using SubscriptionServerLoads = std::unordered_map<ServerId, SubscriptionLoadSample, ServerIdHasher>;

class SubscriptionLoadEstimator {
public:
    bool Update(
        std::string_view info,
        SubscriptionBalancingStrategy strategy,
        std::chrono::steady_clock::time_point now,
        std::chrono::milliseconds max_age
    );

    std::optional<SubscriptionLoadSample> GetSample() const { return sample_; }

    void Reset();

private:
    std::optional<double> cpu_counter_;
    std::chrono::steady_clock::time_point cpu_timestamp_{};
    std::optional<SubscriptionLoadSample> sample_;
};

struct SubscriptionBalanceCandidate {
    ServerId current_server;
    std::size_t pool_index{0};
    std::chrono::steady_clock::time_point subscribed_at;
};

struct SubscriptionBalanceMove {
    std::size_t candidate{0};
    ServerId target;
    bool recovery{false};
};

struct SubscriptionBalanceSession {
    std::optional<std::chrono::steady_clock::time_point> started_at;
};

struct SubscriptionBalancePlan {
    std::vector<SubscriptionBalanceMove> moves;
    std::vector<SubscriptionBalanceSession> pool_sessions;
    std::size_t active_pools{0};
    std::size_t sessions_started{0};
    std::size_t target_stops{0};
    std::size_t timeout_stops{0};
    std::size_t inactive{0};
    std::size_t missing_load{0};
    std::size_t low_load{0};
    std::size_t no_migration_pair{0};
    std::size_t probability_skips{0};
};

/// @brief Builds a subscription migration plan without executing it.
/// @param subscription_candidates Subscriptions with their current server, index
/// into server_pools, and time of subscription to the current server.
/// @param server_pools Available destination servers grouped by subscription placement
/// domain (a logical shard, a Redis Cluster shard, or the whole cluster).
/// @param server_loads Smoothed node loads and sample timestamps, keyed by server ID.
/// @param pool_sessions Previous balancing sessions indexed like server_pools;
/// missing entries describe idle pools. Updated sessions are returned in the plan.
/// @param balancing_settings Load thresholds, sample age and subscription cooldown limits,
/// maximum migration probability, the shared per-cycle migration budget, and
/// their exponential half-activity excesses in percentage points.
/// @param now Steady-clock time used to check sample age, cooldown and session timeout.
/// @param allow_load_moves Enables load-based migrations. If false, only recovery
/// of subscriptions whose current server is absent from their pool is planned;
/// recovery ignores load samples, probability, budget, and cooldown. Recovery-only
/// calls preserve session start times and do not start or stop sessions.
/// @param draw_probability Draws a uniform value in [0, 1) for each migration probability check.
/// @param generate_index Given a positive count, draws a uniform index in [0, count) to
/// sample eligible subscriptions without replacement or choose a destination.
/// @returns Moves referencing indices in subscription_candidates, and counters of skipped pools
/// and subscriptions grouped by reason.
SubscriptionBalancePlan PlanSubscriptionBalance(
    const std::vector<SubscriptionBalanceCandidate>& subscription_candidates,
    const std::vector<std::vector<ServerId>>& server_pools,
    const SubscriptionServerLoads& server_loads,
    const std::vector<SubscriptionBalanceSession>& pool_sessions,
    const SubscriptionBalancingSettings& balancing_settings,
    std::chrono::steady_clock::time_point now,
    bool allow_load_moves,
    utils::function_ref<double()> draw_probability,
    utils::function_ref<std::size_t(std::size_t)> generate_index = [](auto count) { return utils::RandRange(count); }
);

}  // namespace storages::redis::impl

USERVER_NAMESPACE_END
