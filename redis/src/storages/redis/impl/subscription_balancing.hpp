#pragma once

#include <chrono>
#include <optional>
#include <string_view>

#include <userver/formats/parse/to.hpp>
#include <userver/storages/redis/base.hpp>
#include <userver/yaml_config/yaml_config.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::redis::impl {

enum class SubscriptionBalancingStrategy { kNone, kByCpuLoad, kByNetLoad };
enum class SubscriptionBalancingMetricsLevel { kOff, kBasic, kFull };

struct SubscriptionBalancingSettings {
    SubscriptionBalancingStrategy strategy{SubscriptionBalancingStrategy::kNone};
    SubscriptionBalancingMetricsLevel metrics_level{SubscriptionBalancingMetricsLevel::kBasic};
    std::chrono::milliseconds load_poll_interval{5000};
    std::chrono::milliseconds load_max_age{15000};
};

SubscriptionBalancingSettings
Parse(const yaml_config::YamlConfig& value, formats::parse::To<SubscriptionBalancingSettings>);

struct SubscriptionLoadSample {
    double load;
    std::chrono::steady_clock::time_point timestamp;
};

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

}  // namespace storages::redis::impl

USERVER_NAMESPACE_END
