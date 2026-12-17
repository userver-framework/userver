#include "subscription_statistics.hpp"

#include "subscription_balancing.hpp"

USERVER_NAMESPACE_BEGIN

namespace storages::redis::impl {

void SubscriptionBalancingStatistics::AccountPlan(const SubscriptionBalancePlan& plan) {
    active_pools = plan.active_pools;
    sessions_started += plan.sessions_started;
    target_stops += plan.target_stops;
    timeout_stops += plan.timeout_stops;
    inactive += plan.inactive;
    missing_load += plan.missing_load;
    low_load += plan.low_load;
    no_migration_pair += plan.no_migration_pair;
    probability_skips += plan.probability_skips;
}

void DumpMetric(utils::statistics::Writer& writer, const PubsubChannelStatistics& stats) {
    writer["messages"]["count"] = stats.messages_count;
    writer["messages"]["alien-count"] = stats.messages_alien_count;
    writer["messages"]["size"] = stats.messages_size;
    writer["messages"]["discarded"] = stats.messages_discarded;

    if (stats.server_id) {
        auto diff = std::chrono::steady_clock::now() - stats.subscription_timestamp;
        writer["subscribed-ms"] = std::chrono::duration_cast<std::chrono::milliseconds>(diff).count();

        auto inst_name = stats.server_id->GetDescription();
        if (inst_name.empty()) {
            inst_name = "unknown";
        }
        writer.ValueWithLabels(1, {"redis_instance", inst_name});
    }
}

void DumpMetric(utils::statistics::Writer& writer, const PubsubShardStatistics& stats) {
    for (const auto& [name, channel_stats] : stats.by_channel) {
        writer.ValueWithLabels(channel_stats, {"redis_pubsub_channel", name});
    }
}

void DumpMetric(utils::statistics::Writer& writer, const PubsubClusterStatistics& stats) {
    if (stats.completed_load_migrations) {
        writer["balancing"]["completed"] = utils::statistics::Rate{*stats.completed_load_migrations};
    }
    if (stats.balancing_details) {
        const auto& balancing = *stats.balancing_details;
        auto load_writer = writer["balancing"];
        load_writer["active-pools"] = balancing.active_pools;
        load_writer["sessions-started"] = utils::statistics::Rate{balancing.sessions_started};
        {
            auto stopped_writer = load_writer["sessions-stopped"];
            stopped_writer.ValueWithLabels(utils::statistics::Rate{balancing.target_stops}, {"reason", "target"});
            stopped_writer.ValueWithLabels(utils::statistics::Rate{balancing.timeout_stops}, {"reason", "timeout"});
        }
        load_writer["attempts"] = utils::statistics::Rate{balancing.attempts};
        load_writer["errors"] = utils::statistics::Rate{balancing.errors};
        {
            auto skipped = load_writer["skipped"];
            skipped.ValueWithLabels(utils::statistics::Rate{balancing.inactive}, {"reason", "inactive"});
            skipped.ValueWithLabels(utils::statistics::Rate{balancing.missing_load}, {"reason", "missing_load"});
            skipped.ValueWithLabels(utils::statistics::Rate{balancing.low_load}, {"reason", "low_load"});
            skipped
                .ValueWithLabels(utils::statistics::Rate{balancing.no_migration_pair}, {"reason", "no_migration_pair"});
            skipped.ValueWithLabels(utils::statistics::Rate{balancing.probability_skips}, {"reason", "probability"});
        }
    }
    if (stats.load) {
        const auto& load = *stats.load;
        auto load_writer = writer["balancing"];
        load_writer["nodes"]["total"] = load.nodes;
        load_writer["nodes"]["valid"] = load.valid_nodes;
        load_writer["poll-errors"] = utils::statistics::Rate{load.errors};
        load_writer["load"]["min"] = load.min_load;
        load_writer["load"]["max"] = load.max_load;
        load_writer["load"]["average"] = load.average_load;
        load_writer["load"]["max-age-seconds"] = load.max_age_seconds;
    }
    if (stats.settings.per_shard_stats_enabled) {
        for (const auto& [name, shard_stats] : stats.by_shard) {
            if (stats.per_channel_stats_enabled) {
                writer.ValueWithLabels(shard_stats, {"redis_shard", name});
            } else {
                writer.ValueWithLabels(
                    shard_stats.SumByChannel(),
                    {{"redis_pubsub_channel", "total"}, {"redis_shard", name}}
                );
            }
        }
    }

    if (stats.per_channel_stats_enabled) {
        writer = stats.SumByShards();
    } else {
        writer.ValueWithLabels(stats.SumByShardsAndChannel(), {"redis_pubsub_channel", "total"});
    }
}

}  // namespace storages::redis::impl

USERVER_NAMESPACE_END
