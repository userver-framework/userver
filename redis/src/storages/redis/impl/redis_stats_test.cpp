#include <storages/redis/impl/redis_stats.hpp>
#include <storages/redis/impl/subscription_balancing.hpp>
#include <storages/redis/impl/subscription_statistics.hpp>

#include <userver/utils/statistics/testing.hpp>

#include <gtest/gtest.h>

USERVER_NAMESPACE_BEGIN

namespace storages::redis::impl {
namespace {

TEST(RedisStats, MsetexCommandTimingsAreRegistered) {
    Statistics statistics;

    EXPECT_NE(statistics.command_timings_percentile.find("msetex"), statistics.command_timings_percentile.end());
}

TEST(SubscriptionBalancingStatistics, SessionMetricsKeepIndependentPaths) {
    const PubsubMetricsSettings settings;
    PubsubClusterStatistics statistics{settings, false};
    auto& balancing = statistics.balancing_details.emplace();
    balancing.AccountPlan({.active_pools = 1, .sessions_started = 4, .target_stops = 3, .inactive = 5});
    balancing.AccountPlan({.active_pools = 2, .sessions_started = 3, .timeout_stops = 2, .inactive = 6});
    balancing.attempts = 13;
    const utils::statistics::Snapshot snapshot{statistics};
    EXPECT_EQ(snapshot.SingleMetric("balancing.active-pools").AsInt(), 2);
    EXPECT_EQ(snapshot.SingleMetric("balancing.sessions-started"), utils::statistics::Rate{7});
    EXPECT_EQ(snapshot.SingleMetric("balancing.sessions-stopped", {{"reason", "target"}}), utils::statistics::Rate{3});
    EXPECT_EQ(snapshot.SingleMetric("balancing.sessions-stopped", {{"reason", "timeout"}}), utils::statistics::Rate{2});
    EXPECT_EQ(snapshot.SingleMetric("balancing.skipped", {{"reason", "inactive"}}), utils::statistics::Rate{11});
    EXPECT_EQ(snapshot.SingleMetric("balancing.attempts"), utils::statistics::Rate{13});
}

}  // namespace
}  // namespace storages::redis::impl

USERVER_NAMESPACE_END
