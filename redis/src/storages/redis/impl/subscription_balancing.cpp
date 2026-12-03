#include "subscription_balancing.hpp"

#include <cmath>
#include <stdexcept>
#include <string>

#include <fmt/format.h>

#include <userver/utils/from_string.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::redis::impl {

namespace {

constexpr double kLoadSmoothingFactor = 0.2;
constexpr double kCpuPercent = 100.0;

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
    result.load_max_age = value["load_max_age"].As<std::chrono::milliseconds>(result.load_max_age);
    require(result.load_poll_interval.count() > 0, "load_poll_interval", "set a positive duration");
    require(result.load_max_age / 2 >= result.load_poll_interval, "load_max_age", "must be >= 2 * load_poll_interval");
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

}  // namespace storages::redis::impl

USERVER_NAMESPACE_END
