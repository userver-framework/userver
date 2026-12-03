#include "subscription_statistics.hpp"

USERVER_NAMESPACE_BEGIN

namespace storages::redis::impl {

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
