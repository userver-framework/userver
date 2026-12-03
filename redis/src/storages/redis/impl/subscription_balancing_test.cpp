#include "subscription_balancing.hpp"

#include <string>

#include <gtest/gtest.h>

#include <storages/redis/impl/redis_group.hpp>
#include <userver/formats/yaml/serialize.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::redis::impl {
namespace {

using namespace std::chrono_literals;
const auto kNow = std::chrono::steady_clock::time_point{1000s};

SubscriptionBalancingSettings ParseSettings(const std::string& yaml) {
    return yaml_config::YamlConfig{formats::yaml::FromString(yaml), {}}.As<SubscriptionBalancingSettings>();
}

TEST(SubscriptionBalancingConfig, DefaultsAndGroupPropagation) {
    const auto settings = ParseSettings("{}");
    EXPECT_EQ(settings.strategy, SubscriptionBalancingStrategy::kNone);
    EXPECT_EQ(settings.metrics_level, SubscriptionBalancingMetricsLevel::kBasic);
    EXPECT_EQ(settings.load_poll_interval, 5s);
    EXPECT_EQ(settings.load_max_age, 15s);
    const yaml_config::YamlConfig yaml{
        formats::yaml::FromString(R"(
db: example
config_name: example
subscription_balancing:
  strategy: by_cpu_load
  metrics_level: full
)"),
        {}
    };
    const auto config = MakeSentinelStaticConfig(yaml.As<SubscribeRedisGroup>());
    EXPECT_EQ(config.subscription_balancing.strategy, SubscriptionBalancingStrategy::kByCpuLoad);
    EXPECT_EQ(config.subscription_balancing.metrics_level, SubscriptionBalancingMetricsLevel::kFull);
    EXPECT_EQ(ParseSettings("strategy: by_net_load").strategy, SubscriptionBalancingStrategy::kByNetLoad);
    EXPECT_EQ(ParseSettings("metrics_level: basic").metrics_level, SubscriptionBalancingMetricsLevel::kBasic);
    EXPECT_EQ(ParseSettings("metrics_level: 'off'").metrics_level, SubscriptionBalancingMetricsLevel::kOff);
}

TEST(SubscriptionBalancingConfig, RejectsInvalidValues) {
    for (const auto* yaml : {"strategy: cpu", "metrics_level: invalid", "load_poll_interval: 0s", "load_max_age: 9s"}) {
        SCOPED_TRACE(yaml);
        EXPECT_THROW(ParseSettings(yaml), std::exception);
    }
}

TEST(SubscriptionBalancingConfig, AcceptsSlowPolling) {
    const auto settings = ParseSettings("load_poll_interval: 40s\nload_max_age: 90s");
    EXPECT_EQ(settings.load_poll_interval, 40s);
    EXPECT_EQ(settings.load_max_age, 90s);
}

TEST(SubscriptionLoadEstimator, CpuMainThreadRateAndReset) {
    SubscriptionLoadEstimator estimator;
    const auto strategy = SubscriptionBalancingStrategy::kByCpuLoad;
    ASSERT_TRUE(estimator.Update("used_cpu_sys_main_thread:1\r\nused_cpu_user_main_thread:2\r\n", strategy, kNow, 15s));
    EXPECT_FALSE(estimator.GetSample());
    ASSERT_TRUE(estimator
                    .Update("used_cpu_sys_main_thread:2\r\nused_cpu_user_main_thread:3\r\n", strategy, kNow + 5s, 15s));
    ASSERT_TRUE(estimator.GetSample());
    EXPECT_DOUBLE_EQ(estimator.GetSample()->load, 40);
    ASSERT_TRUE(estimator
                    .Update("used_cpu_sys_main_thread:0\r\nused_cpu_user_main_thread:0\r\n", strategy, kNow + 10s, 15s)
    );
    EXPECT_FALSE(estimator.GetSample());
    EXPECT_FALSE(estimator.Update("used_cpu_sys:1\r\nused_cpu_user:2\r\n", strategy, kNow + 15s, 15s));
}

TEST(SubscriptionLoadEstimator, NetworkSmoothingAndExpiration) {
    SubscriptionLoadEstimator estimator;
    const auto strategy = SubscriptionBalancingStrategy::kByNetLoad;
    ASSERT_TRUE(estimator.Update("# Stats\r\ninstantaneous_output_kbps:100\r\n", strategy, kNow, 15s));
    ASSERT_TRUE(estimator.Update("instantaneous_output_kbps:200", strategy, kNow + 5s, 15s));
    EXPECT_DOUBLE_EQ(estimator.GetSample()->load, 120);
    ASSERT_TRUE(estimator.Update("instantaneous_output_kbps:200", strategy, kNow + 30s, 15s));
    EXPECT_DOUBLE_EQ(estimator.GetSample()->load, 200);
}

TEST(SubscriptionLoadEstimator, InvalidNumbersAreNotIdleNodes) {
    for (const auto* number : {"", "nan", "inf", "-1", "1oops", "1e1000"}) {
        SCOPED_TRACE(number);
        SubscriptionLoadEstimator estimator;
        EXPECT_FALSE(estimator.Update(
            std::string{"instantaneous_output_kbps:"} + number,
            SubscriptionBalancingStrategy::kByNetLoad,
            kNow,
            15s
        ));
        EXPECT_FALSE(estimator.GetSample());
    }
}

}  // namespace
}  // namespace storages::redis::impl

USERVER_NAMESPACE_END
