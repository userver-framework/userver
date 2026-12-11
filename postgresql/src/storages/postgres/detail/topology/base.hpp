#pragma once

#include <cstddef>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

#include <storages/postgres/default_command_controls.hpp>
#include <storages/postgres/detail/connection.hpp>
#include <userver/clients/dns/resolver_fwd.hpp>
#include <userver/concurrent/background_task_storage.hpp>
#include <userver/engine/task/task_processor_fwd.hpp>
#include <userver/error_injection/settings.hpp>
#include <userver/rcu/rcu.hpp>
#include <userver/storages/postgres/cluster_types.hpp>
#include <userver/storages/postgres/dsn.hpp>
#include <userver/storages/postgres/options.hpp>
#include <userver/storages/postgres/statistics.hpp>
#include <userver/testsuite/postgres_control.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::postgres::detail::topology {

class TopologyBase {
public:
    using DsnIndex = size_t;
    struct DsnIndices final {
        // all alive indices
        std::vector<DsnIndex> indices{};

        // index with lowest RTT
        std::optional<DsnIndex> nearest{};

        // alive indices within the configured EWMA RTT threshold of the fastest host
        std::vector<DsnIndex> acceptable_indices{};

        const std::vector<DsnIndex>& GetRoundRobinIndices() const noexcept {
            return acceptable_indices.empty() ? indices : acceptable_indices;
        }
    };
    using DsnIndicesByType = std::unordered_map<ClusterHostType, DsnIndices, ClusterHostTypeHash>;

    TopologyBase(
        engine::TaskProcessor& bg_task_processor,
        DsnList dsns,
        clients::dns::Resolver* resolver,
        const TopologySettings& topology_settings,
        const ConnectionSettings& conn_settings,
        const DefaultCommandControls& default_cmd_ctls,
        const testsuite::PostgresControl& testsuite_pg_ctl,
        error_injection::Settings ei_settings,
        USERVER_NAMESPACE::utils::statistics::MetricsStoragePtr metrics,
        std::shared_ptr<DsnAddressHints> address_hints = {}
    );

    virtual ~TopologyBase() = default;

    const DsnList& GetDsnList() const;
    void SetTopologySettings(const TopologySettings&);
    const TopologySettings& GetTopologySettings() const;
    const testsuite::PostgresControl& GetTestsuiteControl() const;

    /// Currently determined host types and their accessible DSN indices
    virtual rcu::ReadablePtr<DsnIndicesByType> GetDsnIndicesByType() const = 0;

    /// Currently accessible hosts
    virtual rcu::ReadablePtr<DsnIndices> GetAliveDsnIndices() const = 0;

    // Returns statistics for each DSN in DsnList
    virtual const std::vector<decltype(InstanceStatistics::topology)>& GetDsnStatistics() const = 0;

protected:
    std::unique_ptr<Connection> MakeTopologyConnection(DsnIndex);

private:
    engine::TaskProcessor& bg_task_processor_;
    concurrent::BackgroundTaskStorageCore bg_task_storage_;
    const DsnList dsns_;
    clients::dns::Resolver* resolver_;
    const std::shared_ptr<DsnAddressHints> address_hints_;
    TopologySettings topology_settings_;
    const ConnectionSettings conn_settings_;
    const DefaultCommandControls default_cmd_ctls_;
    const testsuite::PostgresControl testsuite_pg_ctl_;
    const error_injection::Settings ei_settings_;
    USERVER_NAMESPACE::utils::statistics::MetricsStoragePtr metrics_;
};

}  // namespace storages::postgres::detail::topology

USERVER_NAMESPACE_END
