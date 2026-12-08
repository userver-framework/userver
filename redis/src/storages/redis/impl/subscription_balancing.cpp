#include "subscription_balancing.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string>
#include <unordered_map>

#include <fmt/format.h>

#include <userver/utils/from_string.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::redis::impl {

namespace {

constexpr double kLoadSmoothingFactor = 0.2;
constexpr double kCpuPercent = 100.0;
constexpr double kLoadRatioPercent = 100.0;

double LoadDeviationPercent(double load, long double average_load) {
    if (average_load == 0) {
        return 0;
    }
    return static_cast<double>((load - average_load) * kLoadRatioPercent / average_load);
}

double DeviationExcess(double deviation, double threshold, std::size_t node_count) {
    // Rounding a load or the mean affects the ratio load/mean, before subtracting 100 percentage points.
    // Allow for the double inputs and result, and for each addition when summing the loads in long double.
    const auto relative_roundoff =
        2 * std::numeric_limits<double>::epsilon() + node_count * std::numeric_limits<long double>::epsilon();
    const auto tolerance = (kLoadRatioPercent + std::abs(deviation)) * relative_roundoff;
    const auto excess = deviation - threshold;
    return std::abs(excess) <= tolerance ? 0.0 : excess;
}

/// @brief Returns exponential balancing activity: 1 - 2^(-excess_percent / half_excess_percent).
/// @param excess_percent Nonnegative excess above the upper load boundary, in
/// percentage points of the pool's average load:
/// max(0, 100 * (load / average_load - 1) - target_load_deviation_percent).
/// @param half_excess_percent Positive, finite excess at which activity is 0.5.
/// Smaller values give higher activity for the same excess.
/// @returns A coefficient in [0, 1] used to scale migration probability or the
/// migration budget range from one to its maximum. For excesses 0, h, and 2h,
/// where h = half_excess_percent, activity is 0, 0.5, and 0.75, respectively.
double ExponentialActivity(double excess_percent, double half_excess_percent) {
    return -std::expm1(-std::numbers::ln2 * (excess_percent / half_excess_percent));
}

std::size_t MigrationLimit(double excess_percent, const SubscriptionBalancingSettings& settings) {
    const auto maximum_extra_moves = settings.max_migrations_per_cycle - 1;
    const auto amount =
        static_cast<double>(maximum_extra_moves) *
        ExponentialActivity(excess_percent, settings.migration_limit_half_excess_percent);
    const auto rounded = std::round(amount + 2 * std::numeric_limits<double>::epsilon() * std::max(1.0, amount));
    if (rounded >= static_cast<double>(maximum_extra_moves)) {
        return settings.max_migrations_per_cycle;
    }
    return 1 + static_cast<std::size_t>(rounded);
}

std::optional<double> ReadInfoNumber(std::string_view info, std::string_view key) {
    while (!info.empty()) {
        const auto end = info.find('\n');
        auto line = info.substr(0, end);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (line.starts_with(key) && line.size() > key.size() && line[key.size()] == ':') {
            line.remove_prefix(key.size() + 1);
            const auto number = utils::FromStringNoThrow<double>(line);
            if (!number || !std::isfinite(*number) || *number < 0) {
                return std::nullopt;
            }
            return *number;
        }
        if (end == std::string_view::npos) {
            break;
        }
        info.remove_prefix(end + 1);
    }
    return std::nullopt;
}

struct SourceActivity {
    double excess_percent{0};
    double probability{0};
};

struct PoolBalanceState {
    std::unordered_map<ServerId, SourceActivity, ServerIdHasher> servers;
    std::vector<ServerId> receiver_servers;
};

}  // namespace

SubscriptionBalancingSettings
Parse(const yaml_config::YamlConfig& value, formats::parse::To<SubscriptionBalancingSettings>) {
    SubscriptionBalancingSettings result;
    const auto require = [&](bool condition, std::string_view field, std::string_view constraint) {
        if (!condition) {
            throw std::runtime_error(fmt::format("{}.{}: {}", value.GetPath(), field, constraint));
        }
    };
    const auto strategy = value["strategy"].As<std::string>("none");
    if (strategy == "by_cpu_load") {
        result.strategy = SubscriptionBalancingStrategy::kByCpuLoad;
    } else if (strategy == "by_net_load") {
        result.strategy = SubscriptionBalancingStrategy::kByNetLoad;
    } else {
        require(strategy == "none", "strategy", "use none, by_cpu_load or by_net_load");
    }
    const auto metrics_level = value["metrics_level"].As<std::string>("basic");
    if (metrics_level == "off") {
        result.metrics_level = SubscriptionBalancingMetricsLevel::kOff;
    } else if (metrics_level == "full") {
        result.metrics_level = SubscriptionBalancingMetricsLevel::kFull;
    } else {
        require(metrics_level == "basic", "metrics_level", "use off, basic or full");
    }
    result.load_poll_interval = value["load_poll_interval"].As<std::chrono::milliseconds>(result.load_poll_interval);
    result.rebalance_interval =
        value["rebalance_interval"]
            .As<std::chrono::milliseconds>(std::max(result.rebalance_interval, result.load_poll_interval));
    result.load_max_age = value["load_max_age"].As<std::chrono::milliseconds>(result.load_max_age);
    result.min_load = value["min_load"].As<double>(result.min_load);
    result.deviation_threshold_percent =
        value["deviation_threshold_percent"].As<double>(result.deviation_threshold_percent);
    result.target_load_deviation_percent =
        value["target_load_deviation_percent"].As<double>(result.target_load_deviation_percent);
    result.release_timeout = value["release_timeout"].As<std::chrono::milliseconds>(result.release_timeout);
    result.migration_probability = value["migration_probability"].As<double>(result.migration_probability);
    result.migration_limit_half_excess_percent =
        value["migration_limit_half_excess_percent"].As<double>(result.migration_limit_half_excess_percent);
    result.migration_probability_half_excess_percent =
        value["migration_probability_half_excess_percent"].As<double>(result.migration_probability_half_excess_percent);
    const auto max_migrations = value["max_migrations_per_cycle"].As<int>(result.max_migrations_per_cycle);
    constexpr auto kMaxClockInterval = std::chrono::duration_cast<
        std::chrono::milliseconds>(std::chrono::steady_clock::duration::max());
    require(result.rebalance_interval <= kMaxClockInterval, "rebalance_interval", "exceeds the steady clock range");
    require(result.release_timeout <= kMaxClockInterval, "release_timeout", "exceeds the steady clock range");
    require(result.load_poll_interval.count() > 0, "load_poll_interval", "set a positive duration");
    require(
        result.rebalance_interval >= result.load_poll_interval,
        "rebalance_interval",
        "must be >= load_poll_interval"
    );
    require(result.load_max_age / 2 >= result.load_poll_interval, "load_max_age", "must be >= 2 * load_poll_interval");
    require(std::isfinite(result.min_load) && result.min_load >= 0, "min_load", "must be finite and >= 0");
    require(
        std::isfinite(result.target_load_deviation_percent) && result.target_load_deviation_percent > 0 &&
            result.target_load_deviation_percent < kLoadRatioPercent,
        "target_load_deviation_percent",
        "must be finite and between 0 and 100, exclusively"
    );
    require(
        std::isfinite(result.deviation_threshold_percent
        ) && result.deviation_threshold_percent >= result.target_load_deviation_percent,
        "deviation_threshold_percent",
        "must be finite and >= target_load_deviation_percent"
    );
    require(result.release_timeout.count() > 0, "release_timeout", "set a positive duration");
    require(
        std::isfinite(result.migration_probability) && result.migration_probability >= 0 &&
            result.migration_probability <= 1,
        "migration_probability",
        "must be between 0 and 1, inclusively"
    );
    require(max_migrations > 0, "max_migrations_per_cycle", "set a positive integer");
    require(
        std::isfinite(result.migration_limit_half_excess_percent) && result.migration_limit_half_excess_percent > 0,
        "migration_limit_half_excess_percent",
        "must be finite and > 0"
    );
    require(
        std::isfinite(result.migration_probability_half_excess_percent
        ) && result.migration_probability_half_excess_percent > 0,
        "migration_probability_half_excess_percent",
        "must be finite and > 0"
    );
    result.max_migrations_per_cycle = max_migrations;
    return result;
}

void SubscriptionLoadEstimator::Reset() {
    cpu_counter_.reset();
    sample_.reset();
}

bool SubscriptionLoadEstimator::Update(
    std::string_view info,
    SubscriptionBalancingStrategy strategy,
    std::chrono::steady_clock::time_point now,
    std::chrono::milliseconds max_age
) {
    std::optional<double> load;
    if (sample_ && now - sample_->timestamp > max_age) {
        Reset();
    }
    if (strategy == SubscriptionBalancingStrategy::kByCpuLoad) {
        const auto system = ReadInfoNumber(info, "used_cpu_sys_main_thread");
        const auto user = ReadInfoNumber(info, "used_cpu_user_main_thread");
        if (!system || !user || !std::isfinite(*system + *user)) {
            Reset();
            return false;
        }
        const auto counter = *system + *user;
        if (cpu_counter_ && now > cpu_timestamp_ && now - cpu_timestamp_ <= max_age && counter >= *cpu_counter_) {
            load =
                kCpuPercent * (counter - *cpu_counter_) / std::chrono::duration<double>(now - cpu_timestamp_).count();
        } else {
            sample_.reset();
        }
        cpu_counter_ = counter;
        cpu_timestamp_ = now;
        if (!load) {
            return true;
        }
    } else if (strategy == SubscriptionBalancingStrategy::kByNetLoad) {
        load = ReadInfoNumber(info, "instantaneous_output_kbps");
    }
    if (!load || !std::isfinite(*load)) {
        Reset();
        return false;
    }
    if (sample_) {
        *load = kLoadSmoothingFactor * *load + (1 - kLoadSmoothingFactor) * sample_->load;
    }
    sample_ = SubscriptionLoadSample{*load, now};
    return true;
}

SubscriptionBalancePlan PlanSubscriptionBalance(
    const std::vector<SubscriptionBalanceCandidate>& subscription_candidates,
    const std::vector<std::vector<ServerId>>& server_pools,
    const SubscriptionServerLoads& server_loads,
    const std::vector<SubscriptionBalanceSession>& pool_sessions,
    const SubscriptionBalancingSettings& balancing_settings,
    std::chrono::steady_clock::time_point now,
    bool allow_load_moves,
    utils::function_ref<double()> draw_probability,
    utils::function_ref<std::size_t(std::size_t)> generate_index
) {
    SubscriptionBalancePlan result;
    result.pool_sessions = pool_sessions;
    result.pool_sessions.resize(server_pools.size());
    const auto target_deviation = balancing_settings.target_load_deviation_percent;
    std::vector<PoolBalanceState> pool_states(server_pools.size());
    for (std::size_t pool_index = 0; pool_index < server_pools.size(); ++pool_index) {
        const auto& available_servers = server_pools[pool_index];
        auto& pool_state = pool_states[pool_index];
        pool_state.servers.reserve(available_servers.size());
        for (const auto& server : available_servers) {
            pool_state.servers.try_emplace(server);
        }
        if (!allow_load_moves || balancing_settings.strategy == SubscriptionBalancingStrategy::kNone) {
            continue;
        }
        auto& session = result.pool_sessions[pool_index];
        if (session.started_at && now - *session.started_at >= balancing_settings.release_timeout) {
            session.started_at.reset();
            ++result.timeout_stops;
            ++result.inactive;
            continue;
        }
        if (available_servers.empty() || (available_servers.size() == 1 && !session.started_at)) {
            continue;
        }
        bool has_valid_loads = true;
        long double total_load = 0;
        double max_load = 0;
        double min_load = std::numeric_limits<double>::max();
        for (const auto& server : available_servers) {
            const auto it = server_loads.find(server);
            if (it == server_loads.end() || now < it->second.timestamp ||
                now - it->second.timestamp > balancing_settings.load_max_age || !std::isfinite(it->second.load) ||
                it->second.load < 0)
            {
                has_valid_loads = false;
                break;
            }
            total_load += it->second.load;
            max_load = std::max(max_load, it->second.load);
            min_load = std::min(min_load, it->second.load);
        }
        if (!has_valid_loads) {
            ++result.missing_load;
            continue;
        }
        const auto node_count = available_servers.size();
        const auto average_load = total_load / node_count;
        const auto max_deviation = LoadDeviationPercent(max_load, average_load);
        const auto max_abs_deviation = std::max(max_deviation, -LoadDeviationPercent(min_load, average_load));
        const auto target_excess = DeviationExcess(max_abs_deviation, target_deviation, node_count);
        if (session.started_at && target_excess <= 0) {
            session.started_at.reset();
            ++result.target_stops;
        }
        if (max_load < balancing_settings.min_load) {
            ++result.low_load;
            continue;
        }
        if (!session.started_at) {
            if (DeviationExcess(max_abs_deviation, balancing_settings.deviation_threshold_percent, node_count) >= 0 &&
                target_excess > 0)
            {
                session.started_at = now;
                ++result.sessions_started;
            } else {
                ++result.inactive;
                continue;
            }
        }
        for (const auto& server : available_servers) {
            const auto deviation = LoadDeviationPercent(server_loads.at(server).load, average_load);
            const auto excess = DeviationExcess(std::abs(deviation), target_deviation, node_count);
            if (excess <= 0) {
                continue;
            }
            if (deviation < 0) {
                pool_state.receiver_servers.push_back(server);
            } else {
                pool_state.servers.at(server) = {
                    excess,
                    balancing_settings.migration_probability *
                        ExponentialActivity(excess, balancing_settings.migration_probability_half_excess_percent)
                };
            }
        }
        if (pool_state.receiver_servers.empty() || DeviationExcess(max_deviation, target_deviation, node_count) <= 0) {
            ++result.no_migration_pair;
        }
    }
    result.active_pools =
        std::count_if(result.pool_sessions.begin(), result.pool_sessions.end(), [](const auto& session) {
            return session.started_at.has_value();
        });
    struct LoadMoveCandidate {
        std::size_t index;
        double probability;
    };
    std::vector<LoadMoveCandidate> eligible;
    double maximum_excess_percent = 0;
    for (std::size_t candidate_index = 0; candidate_index < subscription_candidates.size(); ++candidate_index) {
        const auto& candidate = subscription_candidates[candidate_index];
        const auto& available_servers = server_pools.at(candidate.pool_index);
        if (available_servers.empty()) {
            continue;
        }
        const auto& pool = pool_states[candidate.pool_index];
        const auto source = pool.servers.find(candidate.current_server);
        if (source == pool.servers.end()) {
            const auto target_index = generate_index(available_servers.size());
            result.moves.push_back({candidate_index, available_servers[target_index], true});
            continue;
        }
        const auto& activity = source->second;
        if (activity.excess_percent <= 0 || pool.receiver_servers.empty() ||
            now - candidate.subscribed_at < balancing_settings.rebalance_interval)
        {
            continue;
        }
        if (balancing_settings.migration_probability == 0) {
            ++result.probability_skips;
            continue;
        }
        eligible.push_back({candidate_index, activity.probability});
        maximum_excess_percent = std::max(maximum_excess_percent, activity.excess_percent);
    }

    if (eligible.empty()) {
        return result;
    }
    auto remaining_moves = MigrationLimit(maximum_excess_percent, balancing_settings);
    for (std::size_t count = eligible.size(); count > 0 && remaining_moves > 0; --count) {
        if (count > 1) {
            std::swap(eligible[count - 1], eligible[generate_index(count)]);
        }
        const auto [candidate_index, probability] = eligible[count - 1];
        if (draw_probability() >= probability) {
            ++result.probability_skips;
            continue;
        }
        const auto& receivers = pool_states[subscription_candidates[candidate_index].pool_index].receiver_servers;
        result.moves.push_back({candidate_index, receivers[generate_index(receivers.size())], false});
        --remaining_moves;
    }
    return result;
}

}  // namespace storages::redis::impl

USERVER_NAMESPACE_END
