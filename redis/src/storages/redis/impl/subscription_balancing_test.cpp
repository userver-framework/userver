#include "subscription_balancing.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <random>
#include <set>
#include <string>
#include <utility>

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
    EXPECT_EQ(settings.rebalance_interval, 30s);
    EXPECT_DOUBLE_EQ(settings.min_load, 0);
    EXPECT_DOUBLE_EQ(settings.target_load_deviation_percent, 2);
    EXPECT_DOUBLE_EQ(settings.deviation_threshold_percent, 10);
    EXPECT_EQ(settings.release_timeout, 20min);
    EXPECT_DOUBLE_EQ(settings.migration_probability, 0.5);
    EXPECT_EQ(settings.max_migrations_per_cycle, 300);
    EXPECT_DOUBLE_EQ(settings.migration_limit_half_excess_percent, 150);
    EXPECT_DOUBLE_EQ(settings.migration_probability_half_excess_percent, 150);
    const yaml_config::YamlConfig yaml{
        formats::yaml::FromString(R"(
db: example
config_name: example
subscription_balancing:
  strategy: by_cpu_load
  metrics_level: full
  migration_probability: 0.25
  max_migrations_per_cycle: 3
  migration_limit_half_excess_percent: 75
  migration_probability_half_excess_percent: 250
  min_load: 500
  target_load_deviation_percent: 3
  deviation_threshold_percent: 15
  release_timeout: 3m
)"),
        {}
    };
    const auto config = MakeSentinelStaticConfig(yaml.As<SubscribeRedisGroup>());
    EXPECT_EQ(config.subscription_balancing.strategy, SubscriptionBalancingStrategy::kByCpuLoad);
    EXPECT_EQ(config.subscription_balancing.metrics_level, SubscriptionBalancingMetricsLevel::kFull);
    EXPECT_DOUBLE_EQ(config.subscription_balancing.migration_probability, 0.25);
    EXPECT_EQ(config.subscription_balancing.max_migrations_per_cycle, 3);
    EXPECT_DOUBLE_EQ(config.subscription_balancing.min_load, 500);
    EXPECT_DOUBLE_EQ(config.subscription_balancing.target_load_deviation_percent, 3);
    EXPECT_DOUBLE_EQ(config.subscription_balancing.deviation_threshold_percent, 15);
    EXPECT_EQ(config.subscription_balancing.release_timeout, 3min);
    EXPECT_DOUBLE_EQ(config.subscription_balancing.migration_limit_half_excess_percent, 75);
    EXPECT_DOUBLE_EQ(config.subscription_balancing.migration_probability_half_excess_percent, 250);
    EXPECT_EQ(ParseSettings("strategy: by_net_load").strategy, SubscriptionBalancingStrategy::kByNetLoad);
    EXPECT_EQ(ParseSettings("metrics_level: basic").metrics_level, SubscriptionBalancingMetricsLevel::kBasic);
    EXPECT_EQ(ParseSettings("metrics_level: 'off'").metrics_level, SubscriptionBalancingMetricsLevel::kOff);
}

TEST(SubscriptionBalancingConfig, RejectsInvalidValues) {
    for (const auto* yaml :
         {"strategy: cpu",
          "metrics_level: invalid",
          "load_poll_interval: 0s",
          "rebalance_interval: 1s",
          "load_max_age: 9s",
          "min_load: -1",
          "min_load: .nan",
          "min_load: .inf",
          "min_load: invalid",
          "target_load_deviation_percent: 0",
          "target_load_deviation_percent: -1",
          "target_load_deviation_percent: 100",
          "target_load_deviation_percent: 101",
          "target_load_deviation_percent: .nan",
          "target_load_deviation_percent: .inf",
          "target_load_deviation_percent: invalid",
          "deviation_threshold_percent: -1",
          "deviation_threshold_percent: 1",
          "deviation_threshold_percent: .nan",
          "deviation_threshold_percent: .inf",
          "deviation_threshold_percent: invalid",
          "release_timeout: 0s",
          "release_timeout: -1s",
          "release_timeout: invalid",
          "migration_probability: -0.1",
          "migration_probability: 1.1",
          "max_migrations_per_cycle: 0",
          "max_migrations_per_cycle: -1",
          "max_migrations_per_cycle: 2147483648",
          "migration_limit_half_excess_percent: 0",
          "migration_limit_half_excess_percent: -1",
          "migration_limit_half_excess_percent: .nan",
          "migration_limit_half_excess_percent: .inf",
          "migration_limit_half_excess_percent: invalid",
          "migration_probability_half_excess_percent: 0",
          "migration_probability_half_excess_percent: -1",
          "migration_probability_half_excess_percent: .nan",
          "migration_probability_half_excess_percent: .inf",
          "migration_probability_half_excess_percent: invalid"})
    {
        SCOPED_TRACE(yaml);
        EXPECT_THROW(ParseSettings(yaml), std::exception);
    }
    EXPECT_EQ(ParseSettings("max_migrations_per_cycle: 2147483647").max_migrations_per_cycle, 2147483647u);
    EXPECT_NO_THROW(ParseSettings("migration_probability: 0"));
    EXPECT_NO_THROW(ParseSettings("migration_probability: 1"));
    EXPECT_NO_THROW(ParseSettings("min_load: 0"));
    EXPECT_NO_THROW(ParseSettings("target_load_deviation_percent: 0.1"));
    EXPECT_NO_THROW(ParseSettings("target_load_deviation_percent: 99.9\ndeviation_threshold_percent: 100"));
    EXPECT_DOUBLE_EQ(ParseSettings("min_load: 0.5").min_load, 0.5);
    EXPECT_NO_THROW(ParseSettings("target_load_deviation_percent: 2\ndeviation_threshold_percent: 2"));
    EXPECT_NO_THROW(ParseSettings("deviation_threshold_percent: 200"));
}

TEST(SubscriptionBalancingConfig, SessionAndRebalanceIntervalsFitSteadyClock) {
    constexpr auto kMaxInterval = std::chrono::duration_cast<
        std::chrono::milliseconds>(std::chrono::steady_clock::duration::max());
    for (const std::string field : {"rebalance_interval", "release_timeout"}) {
        SCOPED_TRACE(field);
        EXPECT_NO_THROW(ParseSettings(field + ": " + std::to_string(kMaxInterval.count()) + "ms"));
        EXPECT_THROW(ParseSettings(field + ": " + std::to_string(kMaxInterval.count() + 1) + "ms"), std::exception);
    }
}

TEST(SubscriptionBalancingConfig, AcceptsSlowPolling) {
    const auto settings = ParseSettings("load_poll_interval: 40s\nload_max_age: 90s");
    EXPECT_EQ(settings.load_poll_interval, 40s);
    EXPECT_EQ(settings.load_max_age, 90s);
    EXPECT_EQ(settings.rebalance_interval, 40s);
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

std::size_t LastIndex(std::size_t count) { return count - 1; }

double UnexpectedProbabilityDraw() {
    ADD_FAILURE() << "Unexpected migration probability check";
    return 0.0;
}

class SubscriptionBalancePlanner : public ::testing::Test {
public:
    const ServerId hot = ServerId::Generate();
    const ServerId cold = ServerId::Generate();
    std::vector<std::vector<ServerId>> server_pools{{hot, cold}};
    SubscriptionServerLoads server_loads{{hot, {80, kNow}}, {cold, {20, kNow}}};
    SubscriptionBalancingSettings balancing_settings = [] {
        SubscriptionBalancingSettings value;
        value.strategy = SubscriptionBalancingStrategy::kByNetLoad;
        value.migration_probability = 1;
        value.max_migrations_per_cycle = 1;
        value.migration_limit_half_excess_percent = 0.001;
        value.migration_probability_half_excess_percent = 0.001;
        return value;
    }();
    std::vector<SubscriptionBalanceCandidate> subscription_candidates{{hot, 0, kNow - 60s}};

    std::vector<SubscriptionBalanceSession> pool_sessions;

    SubscriptionBalancePlan Plan(
        bool load_moves = true,
        double probability_draw = 0.5,
        utils::function_ref<std::size_t(std::size_t)> generate_index = [](std::size_t) { return 0u; },
        std::chrono::steady_clock::time_point now = kNow
    ) const {
        return PlanSubscriptionBalance(
            subscription_candidates,
            server_pools,
            server_loads,
            pool_sessions,
            balancing_settings,
            now,
            load_moves,
            [probability_draw] { return probability_draw; },
            generate_index
        );
    }

    SubscriptionBalancePlan Cycle(std::chrono::steady_clock::time_point now, bool load_moves = true) {
        for (auto& [server, sample] : server_loads) {
            sample.timestamp = now;
        }
        auto plan = Plan(load_moves, 0.5, LastIndex, now);
        pool_sessions = plan.pool_sessions;
        return plan;
    }
};

TEST_F(SubscriptionBalancePlanner, SessionStartsAtThresholdAndStopsAtTarget) {
    server_loads.at(hot).load = 109;
    server_loads.at(cold).load = 91;
    EXPECT_EQ(Cycle(kNow).inactive, 1);
    server_loads.at(hot).load = 111.1;
    server_loads.at(cold).load = 90.9;
    const auto started = Cycle(kNow + 30s);
    EXPECT_EQ(started.sessions_started, 1);
    EXPECT_EQ(started.active_pools, 1);
    EXPECT_EQ(started.moves.size(), 1);
    server_loads.at(hot).load = 103;
    server_loads.at(cold).load = 97;
    const auto active = Cycle(kNow + 60s);
    EXPECT_EQ(active.moves.size(), 1);
    EXPECT_EQ(active.pool_sessions.front().started_at, kNow + 30s);
    EXPECT_EQ(active.sessions_started, 0);
    server_loads.at(hot).load = 104.04;
    server_loads.at(cold).load = 99.96;
    const auto stopped = Cycle(kNow + 90s);
    EXPECT_EQ(stopped.target_stops, 1);
    EXPECT_EQ(stopped.active_pools, 0);
    EXPECT_TRUE(stopped.moves.empty());
    server_loads.at(hot).load = 103;
    server_loads.at(cold).load = 97;
    EXPECT_TRUE(Cycle(kNow + 120s).moves.empty());
}

TEST_F(SubscriptionBalancePlanner, FreshLoadFromLastAvailableNodeEndsSession) {
    server_loads.at(hot).load = 110;
    server_loads.at(cold).load = 90;
    subscription_candidates.front().subscribed_at = kNow;
    ASSERT_EQ(Cycle(kNow).sessions_started, 1);

    server_pools.front() = {hot};
    server_loads.erase(hot);
    EXPECT_EQ(Cycle(kNow + 30s).active_pools, 1);

    const auto now = kNow + 60s;
    server_loads.emplace(hot, SubscriptionLoadSample{100, now - balancing_settings.load_max_age - 1ms});
    const auto stale = Plan(true, 0.5, LastIndex, now);
    EXPECT_EQ(stale.missing_load, 1);
    EXPECT_EQ(stale.active_pools, 1);

    server_loads.at(hot).timestamp = now;
    auto stopped = Plan(true, 0.5, LastIndex, now);
    EXPECT_EQ(stopped.target_stops, 1);
    EXPECT_EQ(stopped.active_pools, 0);

    pool_sessions = std::move(stopped.pool_sessions);
    server_pools.front().push_back(cold);
    server_loads.at(hot).load = 103;
    server_loads.at(cold).load = 97;
    const auto recovered = Cycle(kNow + 90s);
    EXPECT_EQ(recovered.active_pools, 0);
    EXPECT_TRUE(recovered.moves.empty());
}

TEST_F(SubscriptionBalancePlanner, ReleaseTimeoutIsNotExtendedByMoves) {
    balancing_settings.release_timeout = 3min;
    ASSERT_EQ(Cycle(kNow).sessions_started, 1);
    server_loads.at(hot).load = 103;
    server_loads.at(cold).load = 97;
    EXPECT_EQ(Cycle(kNow + 150s).moves.size(), 1);
    const auto stopped = Cycle(kNow + 3min);
    EXPECT_EQ(stopped.timeout_stops, 1);
    EXPECT_EQ(stopped.active_pools, 0);
    EXPECT_TRUE(stopped.moves.empty());
    EXPECT_TRUE(Cycle(kNow + 4min).moves.empty());
    server_loads.at(hot).load = 110;
    server_loads.at(cold).load = 90;
    EXPECT_EQ(Cycle(kNow + 5min).sessions_started, 1);
}

TEST_F(SubscriptionBalancePlanner, UnderloadedNodeCanReachStartThreshold) {
    const auto third = ServerId::Generate();
    server_pools.front().push_back(third);
    server_loads = {{hot, {105, kNow}}, {cold, {90, kNow}}, {third, {105, kNow}}};
    const auto started = Cycle(kNow);
    EXPECT_EQ(started.sessions_started, 1);
    EXPECT_EQ(started.moves.size(), 1);
}

TEST_F(SubscriptionBalancePlanner, InactivePoolDoesNotIncreaseMigrationBudget) {
    const auto other_hot = ServerId::Generate();
    const auto other_cold = ServerId::Generate();
    server_pools.push_back({other_hot, other_cold});
    server_loads = {{hot, {103, kNow}}, {cold, {97, kNow}}, {other_hot, {109, kNow}}, {other_cold, {91, kNow}}};
    pool_sessions = {{kNow - 30s}, {std::nullopt}};
    balancing_settings = SubscriptionBalancingSettings{};
    balancing_settings.strategy = SubscriptionBalancingStrategy::kByNetLoad;
    subscription_candidates.resize(100, subscription_candidates.front());
    subscription_candidates.push_back({other_hot, 1, kNow - 60s});
    const auto plan = Plan(true, 0);
    EXPECT_EQ(plan.moves.size(), 2);
    EXPECT_EQ(plan.active_pools, 1);
    EXPECT_EQ(plan.inactive, 1);
    for (const auto& move : plan.moves) {
        EXPECT_EQ(move.target, cold);
    }
}

TEST_F(SubscriptionBalancePlanner, PersistentImbalanceRestartsOnFollowingCycle) {
    ASSERT_EQ(Cycle(kNow).sessions_started, 1);
    const auto stopped = Cycle(kNow + 20min);
    EXPECT_EQ(stopped.timeout_stops, 1);
    EXPECT_EQ(stopped.sessions_started, 0);
    EXPECT_TRUE(stopped.moves.empty());
    const auto restarted = Cycle(kNow + 20min + 30s);
    EXPECT_EQ(restarted.sessions_started, 1);
    EXPECT_EQ(restarted.pool_sessions.front().started_at, kNow + 20min + 30s);
    EXPECT_EQ(restarted.moves.size(), 1);
}

TEST_F(SubscriptionBalancePlanner, MissingSamplesDoNotExtendReleaseTimeout) {
    ASSERT_EQ(Cycle(kNow).sessions_started, 1);
    server_loads.clear();
    const auto paused = Cycle(kNow + 19min);
    EXPECT_EQ(paused.missing_load, 1);
    EXPECT_EQ(paused.active_pools, 1);
    EXPECT_TRUE(paused.moves.empty());
    const auto stopped = Cycle(kNow + 20min);
    EXPECT_EQ(stopped.timeout_stops, 1);
    EXPECT_EQ(stopped.active_pools, 0);
}

TEST_F(SubscriptionBalancePlanner, LowLoadPausesSessionAndZeroLoadReachesTarget) {
    balancing_settings.min_load = 500;
    server_loads.at(hot).load = 1100;
    server_loads.at(cold).load = 900;
    ASSERT_EQ(Cycle(kNow).sessions_started, 1);
    server_loads.at(hot).load = 103;
    server_loads.at(cold).load = 97;
    const auto paused = Cycle(kNow + 19min);
    EXPECT_EQ(paused.low_load, 1);
    EXPECT_EQ(paused.active_pools, 1);
    EXPECT_EQ(paused.pool_sessions.front().started_at, kNow);
    EXPECT_TRUE(paused.moves.empty());
    server_loads.at(hot).load = 0;
    server_loads.at(cold).load = 0;
    const auto stopped = Cycle(kNow + 19min + 30s);
    EXPECT_EQ(stopped.target_stops, 1);
    EXPECT_EQ(stopped.active_pools, 0);
}

TEST_F(SubscriptionBalancePlanner, RecoveryOnlyCallsPreserveSessionUntilLoadCycle) {
    ASSERT_EQ(Cycle(kNow).sessions_started, 1);
    subscription_candidates.front().current_server = ServerId::Generate();
    server_loads.clear();
    const auto recovery = Cycle(kNow + 21min, false);
    ASSERT_EQ(recovery.moves.size(), 1);
    EXPECT_TRUE(recovery.moves.front().recovery);
    EXPECT_EQ(recovery.pool_sessions.front().started_at, kNow);
    EXPECT_EQ(recovery.timeout_stops, 0);
    const auto expired = Cycle(kNow + 22min);
    EXPECT_EQ(expired.timeout_stops, 1);
    ASSERT_EQ(expired.moves.size(), 1);
    EXPECT_TRUE(expired.moves.front().recovery);
}

TEST_F(SubscriptionBalancePlanner, PoolsAndClientsHaveIndependentSessions) {
    const auto other_hot = ServerId::Generate();
    const auto other_cold = ServerId::Generate();
    server_pools.push_back({other_hot, other_cold});
    server_loads.emplace(other_hot, SubscriptionLoadSample{103, kNow});
    server_loads.emplace(other_cold, SubscriptionLoadSample{97, kNow});
    subscription_candidates.push_back({other_hot, 1, kNow - 60s});
    EXPECT_EQ(Cycle(kNow).active_pools, 1);
    server_loads.at(hot).load = 103;
    server_loads.at(cold).load = 97;
    const auto active = Cycle(kNow + 30s);
    ASSERT_EQ(active.moves.size(), 1);
    EXPECT_EQ(active.moves.front().candidate, 0);
    EXPECT_EQ(active.active_pools, 1);
    const auto second_client = PlanSubscriptionBalance(
        subscription_candidates,
        server_pools,
        server_loads,
        {},
        balancing_settings,
        kNow + 30s,
        true,
        [] { return 0.5; }
    );
    EXPECT_EQ(second_client.active_pools, 0);
    EXPECT_TRUE(second_client.moves.empty());
}

TEST_F(SubscriptionBalancePlanner, NoEligiblePairDoesNotCompleteSession) {
    const auto third = ServerId::Generate();
    server_pools.front().push_back(third);
    server_loads = {{hot, {110, kNow}}, {cold, {95, kNow}}, {third, {95, kNow}}};
    ASSERT_EQ(Cycle(kNow).sessions_started, 1);
    server_loads.at(hot).load = 104;
    server_loads.at(cold).load = 98;
    server_loads.at(third).load = 98;
    const auto paused = Cycle(kNow + 30s);
    EXPECT_TRUE(paused.moves.empty());
    EXPECT_EQ(paused.active_pools, 1);
    EXPECT_EQ(paused.target_stops, 0);
    EXPECT_EQ(Cycle(kNow + 20min).timeout_stops, 1);
}

TEST_F(SubscriptionBalancePlanner, ReceiverOnTargetBoundaryIsExcluded) {
    const auto first = ServerId::Generate();
    const auto second = ServerId::Generate();
    const auto edge = ServerId::Generate();
    server_pools = {{first, second, cold, edge, hot}};
    server_loads =
        {{first, {50, kNow}}, {second, {50, kNow}}, {cold, {43, kNow}}, {edge, {49, kNow}}, {hot, {58, kNow}}};
    const auto plan = Plan(true, 0.75, LastIndex);
    ASSERT_EQ(plan.moves.size(), 1);
    EXPECT_EQ(plan.moves.front().target, cold);
}

TEST_F(SubscriptionBalancePlanner, FractionalLoadOnReceiverBoundaryIsExcluded) {
    const auto edge = ServerId::Generate();
    server_pools = {{hot, edge, cold}};
    server_loads = {{hot, {652.60, kNow}}, {edge, {491.96, kNow}}, {cold, {361.44, kNow}}};
    const auto plan = Plan(true, 0);
    ASSERT_EQ(plan.moves.size(), 1);
    EXPECT_EQ(plan.moves.front().target, cold);
}

TEST_F(SubscriptionBalancePlanner, TargetBoundaryStopsSessionInEveryOrder) {
    const auto middle = ServerId::Generate();
    server_loads = {{middle, {100, kNow}}, {hot, {105, kNow}}, {cold, {95, kNow}}};
    pool_sessions.resize(1);
    pool_sessions.front().started_at = kNow - 1s;
    balancing_settings.target_load_deviation_percent = 5;
    const std::array nodes{middle, hot, cold};
    std::array order{0, 1, 2};
    do {
        server_pools = {{nodes[order[0]], nodes[order[1]], nodes[order[2]]}};
        const auto plan = Plan();
        EXPECT_EQ(plan.target_stops, 1);
        EXPECT_EQ(plan.active_pools, 0);
    } while (std::next_permutation(order.begin(), order.end()));
}

TEST_F(SubscriptionBalancePlanner, FractionalPeakAtTargetKeepsPoolIdleAndStopsActiveSession) {
    balancing_settings.target_load_deviation_percent = 80;
    balancing_settings.deviation_threshold_percent = 80;
    // The mean is 5.95, so the busiest node is exactly 80% above it.
    server_pools = {{hot}};
    server_loads = {{hot, {10.71, kNow}}};
    for (int i = 0; i < 7; ++i) {
        const auto node = ServerId::Generate();
        server_pools.front().push_back(node);
        server_loads.emplace(node, SubscriptionLoadSample{5.27, kNow});
    }

    EXPECT_EQ(Plan().sessions_started, 0);
    pool_sessions = {{kNow - 30s}};
    EXPECT_EQ(Plan().target_stops, 1);
}

TEST_F(SubscriptionBalancePlanner, SharedBudgetUsesOnlyEligibleSources) {
    const auto other_hot = ServerId::Generate();
    const auto other_warm = ServerId::Generate();
    const auto other_cold = ServerId::Generate();
    server_pools.push_back({other_hot, other_warm, other_cold});
    server_loads = {
        {hot, {103, kNow}},
        {cold, {97, kNow}},
        {other_hot, {197, kNow}},
        {other_warm, {103, kNow}},
        {other_cold, {0, kNow}}
    };
    pool_sessions = {{kNow - 30s}, {std::nullopt}};
    balancing_settings = SubscriptionBalancingSettings{};
    balancing_settings.strategy = SubscriptionBalancingStrategy::kByNetLoad;
    subscription_candidates.resize(120, subscription_candidates.front());
    EXPECT_EQ(Plan(true, 0).moves.size(), 2);

    subscription_candidates.push_back({other_warm, 1, kNow - 60s});
    subscription_candidates.push_back({other_hot, 1, kNow});
    EXPECT_EQ(Plan(true, 0).moves.size(), 2);

    subscription_candidates.back().subscribed_at = kNow - 60s;
    EXPECT_GT(Plan(true, 0).moves.size(), 2);
}

TEST_F(SubscriptionBalancePlanner, PoolWithoutReceiverDoesNotRaiseSharedBudget) {
    balancing_settings.target_load_deviation_percent = 20;
    balancing_settings.deviation_threshold_percent = 20;
    balancing_settings.max_migrations_per_cycle = 300;
    balancing_settings.migration_limit_half_excess_percent = 150;
    server_loads = {{hot, {121, kNow}}, {cold, {79, kNow}}};
    subscription_candidates.resize(100, subscription_candidates.front());
    ASSERT_EQ(Plan(true, 0).moves.size(), 2);

    const auto source = ServerId::Generate();
    const auto first = ServerId::Generate();
    const auto second = ServerId::Generate();
    server_pools.push_back({source, first, second});
    server_loads.emplace(source, SubscriptionLoadSample{138, kNow});
    server_loads.emplace(first, SubscriptionLoadSample{81, kNow});
    server_loads.emplace(second, SubscriptionLoadSample{81, kNow});
    subscription_candidates.push_back({source, 1, kNow - 60s});
    const auto plan = Plan(true, 0);
    EXPECT_EQ(plan.active_pools, 2);
    EXPECT_EQ(plan.no_migration_pair, 1);
    EXPECT_EQ(plan.moves.size(), 2);
}

TEST_F(SubscriptionBalancePlanner, PoolWithReceiversButNoSourceReportsMissingPair) {
    server_pools = {{cold, hot}};
    server_loads = {{cold, {90, kNow}}, {hot, {102, kNow}}};
    for (int i = 0; i < 4; ++i) {
        const auto node = ServerId::Generate();
        server_pools.front().push_back(node);
        server_loads.emplace(node, SubscriptionLoadSample{102, kNow});
    }

    const auto plan = Plan();
    EXPECT_EQ(plan.active_pools, 1);
    EXPECT_EQ(plan.no_migration_pair, 1);
    EXPECT_TRUE(plan.moves.empty());
}

TEST_F(SubscriptionBalancePlanner, UsesEachSourcesLoadAndChoosesAmongReceivers) {
    const auto warm = ServerId::Generate();
    const auto second_receiver = ServerId::Generate();
    server_pools = {{hot, warm, cold, second_receiver}};
    server_loads = {{hot, {200, kNow}}, {warm, {110, kNow}}, {cold, {50, kNow}}, {second_receiver, {40, kNow}}};
    subscription_candidates.push_back({warm, 0, kNow - 60s});
    balancing_settings.max_migrations_per_cycle = 2;
    balancing_settings.migration_probability_half_excess_percent = 50;
    const auto plan = Plan(true, 0.6, LastIndex);
    ASSERT_EQ(plan.moves.size(), 1);
    EXPECT_EQ(plan.moves.front().candidate, 0);
    EXPECT_EQ(plan.moves.front().target, second_receiver);
    EXPECT_EQ(plan.probability_skips, 1);
}

TEST_F(SubscriptionBalancePlanner, MovesHotToCold) {
    for (const auto strategy : {SubscriptionBalancingStrategy::kByCpuLoad, SubscriptionBalancingStrategy::kByNetLoad}) {
        SCOPED_TRACE(static_cast<int>(strategy));
        balancing_settings.strategy = strategy;
        const auto plan = Plan();
        ASSERT_EQ(plan.moves.size(), 1);
        EXPECT_EQ(plan.moves.front().target, cold);
        EXPECT_FALSE(plan.moves.front().recovery);
    }
}

TEST_F(SubscriptionBalancePlanner, ExponentialHalfActivityAndSharedBudget) {
    const auto third = ServerId::Generate();
    server_pools = {{hot, cold, third}};
    server_loads = {{hot, {252, kNow}}, {cold, {24, kNow}}, {third, {24, kNow}}};
    balancing_settings = SubscriptionBalancingSettings{};
    balancing_settings.strategy = SubscriptionBalancingStrategy::kByNetLoad;
    balancing_settings.target_load_deviation_percent = 2;
    balancing_settings.deviation_threshold_percent = 2;
    subscription_candidates.resize(1000, subscription_candidates.front());
    EXPECT_EQ(Plan(true, 0.249).moves.size(), 151);
    const auto skipped = Plan(true, 0.251);
    EXPECT_TRUE(skipped.moves.empty());
    EXPECT_EQ(skipped.probability_skips, subscription_candidates.size());

    server_loads.at(hot).load = 103;
    server_loads.at(cold).load = 99.5;
    server_loads.at(third).load = 97.5;
    EXPECT_EQ(Plan(true, 0).moves.size(), 2);
    EXPECT_TRUE(Plan(true, 0.01).moves.empty());
}

TEST_F(SubscriptionBalancePlanner, AppliesMigrationProbabilityIndependentlyToEachSubscription) {
    subscription_candidates.resize(1000, subscription_candidates.front());
    balancing_settings.max_migrations_per_cycle = subscription_candidates.size();
    balancing_settings.migration_probability = 0.5;
    std::mt19937 generator{1};
    const auto plan = PlanSubscriptionBalance(
        subscription_candidates,
        server_pools,
        server_loads,
        pool_sessions,
        balancing_settings,
        kNow,
        true,
        [&] { return std::generate_canonical<double, 53>(generator); }
    );
    EXPECT_GE(plan.moves.size(), 400);
    EXPECT_LE(plan.moves.size(), 600);
}

TEST_F(SubscriptionBalancePlanner, OtherPoolsDoNotIncreaseSourceProbability) {
    const auto third = ServerId::Generate();
    const auto other_hot = ServerId::Generate();
    const auto other_cold = ServerId::Generate();
    const auto other_third = ServerId::Generate();
    server_pools = {{hot, cold, third}, {other_hot, other_cold, other_third}};
    server_loads = {
        {hot, {103, kNow}},
        {cold, {99.5, kNow}},
        {third, {97.5, kNow}},
        {other_hot, {300, kNow}},
        {other_cold, {0, kNow}},
        {other_third, {0, kNow}}
    };
    balancing_settings = SubscriptionBalancingSettings{};
    balancing_settings.strategy = SubscriptionBalancingStrategy::kByNetLoad;
    balancing_settings.target_load_deviation_percent = 2;
    balancing_settings.deviation_threshold_percent = 2;
    subscription_candidates.push_back({other_hot, 1, kNow - 60s});
    const auto plan = Plan(true, 0.1);
    ASSERT_EQ(plan.moves.size(), 1);
    EXPECT_EQ(plan.moves.front().candidate, 1);
    EXPECT_EQ(plan.probability_skips, 1);
}

TEST_F(SubscriptionBalancePlanner, LowAndInvalidPoolsDoNotIncreaseExponentialBudget) {
    const auto third = ServerId::Generate();
    const auto low_hot = ServerId::Generate();
    const auto low_cold = ServerId::Generate();
    const auto stale_hot = ServerId::Generate();
    const auto stale_cold = ServerId::Generate();
    server_pools = {{hot, cold, third}, {low_hot, low_cold}, {stale_hot, stale_cold}};
    server_loads = {
        {hot, {1030, kNow}},
        {cold, {995, kNow}},
        {third, {975, kNow}},
        {low_hot, {400, kNow}},
        {low_cold, {0, kNow}},
        {stale_hot, {10000, kNow - 16s}},
        {stale_cold, {0, kNow}}
    };
    balancing_settings = SubscriptionBalancingSettings{};
    balancing_settings.strategy = SubscriptionBalancingStrategy::kByNetLoad;
    balancing_settings.target_load_deviation_percent = 2;
    balancing_settings.deviation_threshold_percent = 2;
    balancing_settings.min_load = 500;
    subscription_candidates.resize(1000, subscription_candidates.front());
    subscription_candidates.push_back({low_hot, 1, kNow - 60s});
    subscription_candidates.push_back({stale_hot, 2, kNow - 60s});
    const auto plan = Plan(true, 0);
    EXPECT_EQ(plan.moves.size(), 2);
    EXPECT_EQ(plan.low_load, 1);
    EXPECT_EQ(plan.missing_load, 1);
    for (const auto& move : plan.moves) {
        EXPECT_EQ(move.target, third);
    }
}

TEST_F(SubscriptionBalancePlanner, ExponentialExtremeScalesRemainBounded) {
    subscription_candidates.resize(1000, subscription_candidates.front());
    balancing_settings.max_migrations_per_cycle = std::numeric_limits<std::size_t>::max();
    balancing_settings.migration_limit_half_excess_percent = 1e-300;
    balancing_settings.migration_probability_half_excess_percent = 1e-300;
    EXPECT_EQ(Plan().moves.size(), subscription_candidates.size());
    balancing_settings.migration_limit_half_excess_percent = 1e300;
    balancing_settings.migration_probability_half_excess_percent = 1e300;
    EXPECT_EQ(Plan(true, 0).moves.size(), 1);
    EXPECT_TRUE(Plan().moves.empty());
}

TEST_F(SubscriptionBalancePlanner, MinimumLoadUsesMaximumAndIncludesThreshold) {
    subscription_candidates.resize(10, subscription_candidates.front());
    balancing_settings.min_load = 500;
    server_loads.at(cold).load = 0;
    server_loads.at(hot).load = 499;
    const auto skipped = Plan();
    EXPECT_TRUE(skipped.moves.empty());
    EXPECT_EQ(skipped.low_load, 1);
    EXPECT_EQ(skipped.no_migration_pair, 0);
    EXPECT_EQ(skipped.missing_load, 0);
    EXPECT_EQ(skipped.probability_skips, 0);
    for (const double load : {500, 501}) {
        server_loads.at(hot).load = load;
        const auto plan = Plan();
        ASSERT_EQ(plan.moves.size(), 1);
        EXPECT_EQ(plan.moves.front().target, cold);
        EXPECT_EQ(plan.low_load, 0);
    }
}

TEST_F(SubscriptionBalancePlanner, MissingLoadTakesPrecedenceOverMinimumLoad) {
    balancing_settings.min_load = 500;
    server_loads.at(cold).timestamp = kNow - 16s;
    const auto stale = Plan();
    EXPECT_TRUE(stale.moves.empty());
    EXPECT_EQ(stale.missing_load, 1);
    EXPECT_EQ(stale.low_load, 0);
    server_loads.erase(cold);
    const auto missing = Plan();
    EXPECT_TRUE(missing.moves.empty());
    EXPECT_EQ(missing.missing_load, 1);
    EXPECT_EQ(missing.low_load, 0);
}

TEST_F(SubscriptionBalancePlanner, MinimumLoadDoesNotBlockOtherPoolsOrRecovery) {
    balancing_settings.min_load = 500;
    const auto second_hot = ServerId::Generate();
    const auto second_cold = ServerId::Generate();
    server_pools.push_back({second_hot, second_cold});
    server_loads.emplace(second_hot, SubscriptionLoadSample{800, kNow});
    server_loads.emplace(second_cold, SubscriptionLoadSample{0, kNow});
    subscription_candidates.push_back({second_hot, 1, kNow - 60s});
    subscription_candidates.push_back({second_hot, 0, kNow});
    const auto plan = Plan();
    EXPECT_EQ(plan.low_load, 1);
    ASSERT_EQ(plan.moves.size(), 2);
    for (const auto& move : plan.moves) {
        if (move.recovery) {
            EXPECT_EQ(move.candidate, 2);
            EXPECT_TRUE(move.target == hot || move.target == cold);
        } else {
            EXPECT_EQ(move.candidate, 1);
            EXPECT_EQ(move.target, second_cold);
        }
    }
}

TEST_F(SubscriptionBalancePlanner, NoneAndEqualLoadsDoNotMoveHealthySubscriptions) {
    balancing_settings.strategy = SubscriptionBalancingStrategy::kNone;
    EXPECT_TRUE(Plan().moves.empty());
    balancing_settings.strategy = SubscriptionBalancingStrategy::kByNetLoad;
    subscription_candidates.resize(100, subscription_candidates.front());
    server_loads.at(hot).load = 20;
    EXPECT_TRUE(Plan().moves.empty());
    server_loads.at(hot).load = 0;
    server_loads.at(cold).load = 0;
    EXPECT_TRUE(Plan().moves.empty());
}

TEST_F(SubscriptionBalancePlanner, ThresholdsAreExclusive) {
    const auto neutral = ServerId::Generate();
    server_pools.front().push_back(neutral);
    server_loads.emplace(neutral, SubscriptionLoadSample{100, kNow});
    for (const double deviation : {2.0, 10.0, 12.5, 50.0}) {
        SCOPED_TRACE(deviation);
        balancing_settings.target_load_deviation_percent = deviation;
        balancing_settings.deviation_threshold_percent = deviation;
        server_loads.at(hot).load = 100 + deviation;
        server_loads.at(cold).load = 100 - deviation - 1;
        server_loads.at(neutral).load = 101;
        EXPECT_TRUE(Plan().moves.empty());
        server_loads.at(hot).load = 100 + deviation + 1;
        server_loads.at(cold).load = 100 - deviation;
        server_loads.at(neutral).load = 99;
        EXPECT_TRUE(Plan().moves.empty());
        server_loads.at(cold).load = 100 - deviation - 1;
        server_loads.at(neutral).load = 100;
        EXPECT_EQ(Plan().moves.size(), 1);
    }
}

TEST_F(SubscriptionBalancePlanner, IdleAndRecoveryOnlyPassesNeedNoRandomDrawsForHealthySubscriptions) {
    subscription_candidates.resize(10, subscription_candidates.front());
    server_loads.at(cold).load = server_loads.at(hot).load;
    for (const bool allow_load_moves : {false, true}) {
        const auto plan = PlanSubscriptionBalance(
            subscription_candidates,
            server_pools,
            server_loads,
            pool_sessions,
            balancing_settings,
            kNow,
            allow_load_moves,
            UnexpectedProbabilityDraw,
            [](std::size_t) {
                ADD_FAILURE() << "Unexpected index draw without eligible subscriptions";
                return 0u;
            }
        );
        EXPECT_TRUE(plan.moves.empty());
    }
}

TEST_F(SubscriptionBalancePlanner, StopsSamplingEligibleSubscriptionsAfterLastMigration) {
    for (const std::size_t eligible_count : {8u, 64u}) {
        subscription_candidates.assign(eligible_count, {hot, 0, kNow - 60s});
        subscription_candidates.insert(subscription_candidates.end(), eligible_count, {hot, 0, kNow});
        std::set<std::size_t> chosen;
        for (const bool choose_last : {false, true}) {
            std::size_t draws = 0;
            const auto plan = PlanSubscriptionBalance(
                subscription_candidates,
                server_pools,
                server_loads,
                pool_sessions,
                balancing_settings,
                kNow,
                true,
                [&] {
                    ++draws;
                    return 0.0;
                },
                [&](std::size_t count) {
                    ++draws;
                    return choose_last ? count - 1 : 0;
                }
            );
            ASSERT_EQ(plan.moves.size(), 1);
            EXPECT_LT(plan.moves.front().candidate, eligible_count);
            EXPECT_LE(draws, 3);
            chosen.insert(plan.moves.front().candidate);
        }
        EXPECT_EQ(chosen.size(), 2);
    }
}

TEST_F(SubscriptionBalancePlanner, ZeroMigrationProbabilityOnlyDrawsForRecovery) {
    balancing_settings.migration_probability = 0;
    subscription_candidates.resize(3, subscription_candidates.front());
    subscription_candidates.push_back({hot, 0, kNow});
    subscription_candidates.push_back({cold, 0, kNow - 60s});
    subscription_candidates.push_back({ServerId::Generate(), 0, kNow});
    std::size_t index_draws = 0;
    const auto plan = PlanSubscriptionBalance(
        subscription_candidates,
        server_pools,
        server_loads,
        pool_sessions,
        balancing_settings,
        kNow,
        true,
        UnexpectedProbabilityDraw,
        [&](std::size_t count) {
            ++index_draws;
            return count - 1;
        }
    );
    EXPECT_EQ(plan.probability_skips, 3);
    ASSERT_EQ(plan.moves.size(), 1);
    EXPECT_TRUE(plan.moves.front().recovery);
    EXPECT_EQ(plan.moves.front().target, cold);
    EXPECT_EQ(index_draws, 1);
}

TEST_F(SubscriptionBalancePlanner, LimitsLoadMigrationsPerCycle) {
    subscription_candidates.resize(100, subscription_candidates.front());
    balancing_settings.max_migrations_per_cycle = 3;
    EXPECT_EQ(Plan().moves.size(), 3);
}

TEST_F(SubscriptionBalancePlanner, LoadMigrationBecomesEligibleAtConfiguredCooldown) {
    balancing_settings.rebalance_interval = 45s;
    subscription_candidates.front().subscribed_at = kNow - 44s;

    EXPECT_TRUE(Cycle(kNow).moves.empty());
    EXPECT_EQ(Cycle(kNow + 1s).moves.size(), 1);
}

TEST_F(SubscriptionBalancePlanner, InvalidLoadSkipsWholePool) {
    server_loads.at(cold).load = std::numeric_limits<double>::quiet_NaN();
    const auto plan = Plan();
    EXPECT_TRUE(plan.moves.empty());
    EXPECT_EQ(plan.missing_load, 1);
}

TEST_F(SubscriptionBalancePlanner, RecoveryIgnoresLoadProbabilityBudgetAndCooldown) {
    balancing_settings.min_load = 500;
    const auto other = ServerId::Generate();
    server_pools = {{cold, other}};
    server_loads.clear();
    balancing_settings.migration_probability = 0;
    subscription_candidates.assign(10, {hot, 0, kNow});
    std::size_t next_index = 0;

    const auto plan = PlanSubscriptionBalance(
        subscription_candidates,
        server_pools,
        server_loads,
        pool_sessions,
        balancing_settings,
        kNow,
        false,
        UnexpectedProbabilityDraw,
        [&](std::size_t count) { return next_index++ % count; }
    );

    ASSERT_EQ(plan.moves.size(), subscription_candidates.size());
    std::set<ServerId> targets;
    for (const auto& move : plan.moves) {
        EXPECT_TRUE(move.recovery);
        targets.insert(move.target);
    }
    EXPECT_EQ(targets, (std::set{cold, other}));
}

TEST_F(SubscriptionBalancePlanner, PoolsShareBudgetAndNeverCrossShards) {
    const auto second_hot = ServerId::Generate();
    const auto second_cold = ServerId::Generate();
    server_pools.push_back({second_hot, second_cold});
    server_pools.emplace_back();
    server_loads.emplace(second_hot, SubscriptionLoadSample{800, kNow});
    server_loads.emplace(second_cold, SubscriptionLoadSample{200, kNow});
    subscription_candidates.push_back({second_hot, 1, kNow - 60s});
    subscription_candidates.push_back({ServerId::Generate(), 2, kNow});
    EXPECT_EQ(Plan().moves.size(), 1);
    balancing_settings.max_migrations_per_cycle = 2;
    const auto plan = Plan();
    ASSERT_EQ(plan.moves.size(), 2);
    std::set<std::pair<std::size_t, ServerId>> moves;
    for (const auto& move : plan.moves) {
        moves.emplace(move.candidate, move.target);
    }
    const decltype(moves) expected{{0, cold}, {1, second_cold}};
    EXPECT_EQ(moves, expected);
}

TEST_F(SubscriptionBalancePlanner, IndependentClientsConvergeAndStopBelowThreshold) {
    constexpr std::size_t kClients = 40;
    constexpr std::size_t kChannels = 20;
    std::vector<std::vector<SubscriptionBalanceCandidate>>
        clients(kClients, std::vector<SubscriptionBalanceCandidate>(kChannels, subscription_candidates.front()));
    std::vector<std::vector<SubscriptionBalanceSession>> sessions(kClients);
    std::vector<std::mt19937> generators;
    generators.reserve(kClients);
    for (std::size_t index = 0; index < kClients; ++index) {
        generators.emplace_back(index);
    }
    balancing_settings = SubscriptionBalancingSettings{};
    balancing_settings.strategy = SubscriptionBalancingStrategy::kByNetLoad;
    std::chrono::steady_clock::time_point now = kNow;
    const auto sample_loads = [&] {
        double first_load = 0;
        for (const auto& client : clients) {
            for (const auto& candidate : client) {
                first_load += candidate.current_server == hot;
            }
        }
        server_loads = {{hot, {first_load, now}}, {cold, {kClients * kChannels - first_load, now}}};
    };
    for (int cycle = 0; cycle < 300; ++cycle) {
        sample_loads();
        for (std::size_t index = 0; index < clients.size(); ++index) {
            const auto plan = PlanSubscriptionBalance(
                clients[index],
                server_pools,
                server_loads,
                sessions[index],
                balancing_settings,
                now,
                true,
                [&] { return std::generate_canonical<double, 53>(generators[index]); },
                [&](std::size_t count) {
                    return std::uniform_int_distribution<std::size_t>{0, count - 1}(generators[index]);
                }
            );
            sessions[index] = plan.pool_sessions;
            for (const auto& move : plan.moves) {
                clients[index][move.candidate].current_server = move.target;
                clients[index][move.candidate].subscribed_at = now;
            }
        }
        now += 60s;
    }
    sample_loads();
    EXPECT_LE(server_loads.at(hot).load, 440);
    EXPECT_GE(server_loads.at(hot).load, 360);
    for (std::size_t index = 0; index < clients.size(); ++index) {
        EXPECT_TRUE(
            PlanSubscriptionBalance(
                clients[index],
                server_pools,
                server_loads,
                sessions[index],
                balancing_settings,
                now,
                true,
                [] { return 0.0; }
            ).moves.empty()
        );
    }
}

}  // namespace
}  // namespace storages::redis::impl

USERVER_NAMESPACE_END
