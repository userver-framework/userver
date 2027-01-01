#pragma once

/// @file userver/storages/postgres/component.hpp
/// @brief @copybrief components::Postgres

#include <chrono>
#include <memory>
#include <vector>

#include <userver/components/component_base.hpp>
#include <userver/dynamic_config/snapshot.hpp>
#include <userver/engine/mutex.hpp>
#include <userver/storages/postgres/database.hpp>
#include <userver/storages/secdist/secdist.hpp>
#include <userver/utils/statistics/fwd.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::postgres::detail {

class SvcbDiscovery;

}  // namespace storages::postgres::detail

namespace components {

/// @ingroup userver_components
///
/// @brief PosgreSQL client component
///
/// Provides access to a PostgreSQL cluster.
///
/// ## Dynamic options:
/// * @ref POSTGRES_DEFAULT_COMMAND_CONTROL
/// * @ref POSTGRES_HANDLERS_COMMAND_CONTROL
/// * @ref POSTGRES_QUERIES_COMMAND_CONTROL
/// * @ref POSTGRES_CONNECTION_POOL_SETTINGS
/// * @ref POSTGRES_TOPOLOGY_SETTINGS
/// * @ref POSTGRES_CONNECTION_SETTINGS
/// * @ref POSTGRES_STATEMENT_METRICS_SETTINGS
/// * @ref POSTGRES_CONNLIMIT_MODE_AUTO_ENABLED
/// * @ref POSTGRES_RTT_THRESHOLD_ENABLED
///
/// ## Static configuration example:
///
/// ```
///  # yaml
///  postgres-taxi:
///    dbalias: taxi
///    blocking_task_processor: task-processor-name
///    max_replication_lag: 60s
///    min_pool_size: 4
///    max_pool_size: 15
///    max_queue_size: 200
///    max_statement_metrics: 50
/// ```
/// You must specify either `dbalias` or `dbconnection`.
/// If the component is configured with an alias, it will lookup connection data
/// in Secdist.
///
/// It is a common practice to provide a database connection string via
/// environment variables. To retrieve a value from the environment use
/// `dbconnection#env: THE_ENV_VARIABLE_WITH_CONNECTION_STRING` as described
/// in yaml_config::YamlConfig.
///
/// You must specify `blocking_task_processor` as well.
///
/// `max_replication_lag` can be used to tune replication lag limit for replicas.
/// Once the replica lag exceeds this value it will be automatically disabled.
/// Note, however, that client-size lag detection is not precise in nature
/// and can only provide the precision of couple seconds.
///
/// `rtt_threshold` limits how much slower than the fastest eligible host a host may be to remain preferred when no
/// selection strategy is specified or when `kRoundRobin` is requested. It defaults to 20ms. Slower hosts remain
/// available and are used when no eligible host has a known RTT. Zero is a valid threshold, and the maximum is one
/// minute. @ref POSTGRES_RTT_THRESHOLD_ENABLED is enabled by default and controls whether the preference is applied.
/// RTT is an exponentially weighted moving average with latest-sample weight 0.2, and the same RTT estimate is used
/// by nearest selection and metrics.
///
/// ## Secdist format
///
/// A PosgreSQL alias in secdist is described as a JSON array of objects
/// containing a single cluster description. There are two formats of describing
/// a cluster, the first one assigns predefined roles to DSNs, the second one
/// is just a list of DSNs and the Postgres component takes care of discovering
/// the cluster's topology itself.
///
/// Note that if the `dbalias` option is provided and components::Secdist component has `update-period` other
/// than 0, then new connections are created or gracefully closed as the secdist configuration change to new value.
///
/// ### Predefined roles
///
/// In predefined roles format the component requires single-host connection
/// strings.
///
/// ```json
/// {
///   "shard_number" : 0,
///   "master": "host=localhost dbname=example",
///   "sync_slave": "host=localhost dbname=example",
///   "slaves": [
///     "host=localhost dbname=example"
///   ]
/// }
/// ```
///
/// The predefined roles format is deprecated and the support will be removed
/// soon.
///
/// ### Automatic discovery
///
/// In automatic discovery format the connection strings are any valid
/// PostgreSQL connection strings including multi-host ones with the exception
/// of `target_session_attrs` which will be ignored.
///
/// ```json
/// {
///   "shard_number" : 0,
///   "hosts": [
///     "host=host1,host2,host3 dbname=example",
///     "postgresql://host1:5432,host2:6432,host3:12000/example"
///   ]
/// }
/// ```
///
/// The `shard_number` parameter is required in both formats and must match the
/// index of cluster description object in the alias array.
///
/// ## Experimental SVCB discovery
///
/// Use a cluster name instead of listing individual hosts:
///
/// @snippet postgresql/src/storages/postgres/tests/svcb_discovery_test.cpp PostgreSQL SVCB discovery config
///
/// The driver queries `_postgresql.cluster.example.com` before opening connections.
/// Adding `pg3.cluster.example.com` to the SVCB records adds a pool on refresh;
/// no DSN change is needed. The cluster name itself is never a fallback server.
/// Startup fails without at least two compatible endpoints. With `dbalias`,
/// supply one service DSN per shard in secdist. Credentials can rotate, but
/// changing a cluster name requires a restart.
///
/// For fallback on startup, use `dns-svcb-names` **instead of** `dns-svcb`.
/// Provide one explicit SVCB owner per shard and at least two fallback hosts
/// per shard with identical non-endpoint options. The first usable SVCB answer
/// replaces the fallback hosts. Both modes require async DNS and c-ares >= 1.28.
///
/// SVCB targets identify pools and supply addresses, not the TLS identity.
/// For discovered endpoints libpq receives `host=cluster.example.com` and
/// `hostaddr` set to the target IPs. In explicit mode the cluster name is the
/// configured owner without leading service labels (e.g. `_5432._postgresql.`).
/// Static fallback hosts retain their own names before discovery succeeds.
/// Use `sslmode=verify-full`: each endpoint must then present a certificate
/// valid for the cluster name. The driver does not override `sslmode`; without
/// hostname verification, DNS can redirect connections to unrelated servers.
/// Credentials and database are preserved. For discovered endpoints, match
/// `.pgpass` against the cluster name and the effective port.
///
/// This experimental PostgreSQL binding uses all compatible ServiceMode records
/// as members, not just the lowest priority. Roles, replication lag and RTT are
/// still checked through PostgreSQL without changes to the discovery algorithm.
/// Candidates have canonical hostname/port order. Priority is not a primary hint
/// or a split-brain tie-breaker. Unknown optional metadata is ignored.
/// Supports `port` (defaulting to the DSN port or 5432), `ipv4hint` and
/// `ipv6hint`. Additional A/AAAA and hints permit immediate connection while
/// ordinary A/AAAA resolution verifies the potentially incomplete suggestions.
/// Suggestions are private to discovered DSNs, never inserted into the shared DNS
/// cache. Suggestions are supplied only when opening a connection; A/AAAA
/// completion does not change DSNs or recreate pools.
/// Existing known addresses take precedence over hints.
/// Unsupported mandatory parameters, ALPN and ECH records
/// are skipped. Malformed recognized parameters reject the entire RRset, retaining
/// last-good membership instead of silently removing the affected endpoint.
/// CNAME, AliasMode, root targets and RRsets with fewer than two compatible
/// endpoints are not supported. The last restriction
/// avoids switching to the existing one-DSN mode, which assumes a primary.
///
/// Lookups have a one-second deadline. Refreshes follow the RRset TTL (bounded
/// to 1s..1h, without jitter). After startup, DNS errors and unusable responses
/// preserve the last good membership or the configured fallback hosts;
/// they are retried after five seconds. This does not bypass the existing SQL
/// topology-check interval or accelerate primary selection.
///
/// Please see [PostgreSQL documentation](https://www.postgresql.org/docs/12/libpq-connect.html#LIBPQ-CONNSTRING)
/// on connection strings.
///
/// ## Static options of components::Postgres :
/// @include{doc} scripts/docs/en/components_schema/postgresql/src/storages/postgres/component.md
///
/// Options inherited from @ref components::ComponentBase :
/// @include{doc} scripts/docs/en/components_schema/core/src/components/impl/component_base.md
class Postgres : public ComponentBase {
public:
    /// Default shard number
    static constexpr size_t kDefaultShardNumber = 0;
    /// Default command control
    static constexpr storages::postgres::CommandControl kDefaultCommandControl{
        std::chrono::milliseconds{500},  // network timeout
        std::chrono::milliseconds{250}   // statement timeout
    };

    /// Component constructor
    Postgres(const ComponentConfig&, const ComponentContext&);
    /// Component destructor
    ~Postgres() override;

    /// Cluster accessor for default shard number
    storages::postgres::ClusterPtr GetCluster() const;

    /// Cluster accessor for specific shard number
    storages::postgres::ClusterPtr GetClusterForShard(size_t shard) const;

    /// Get total shard count
    size_t GetShardCount() const;

    /// Get database object
    storages::postgres::DatabasePtr GetDatabase() const { return database_; }

    /// Reports statistics for PostgreSQL driver
    void ExtendStatistics(utils::statistics::Writer& writer);

    static yaml_config::Schema GetStaticConfigSchema();

private:
    void OnConfigUpdate(const dynamic_config::Snapshot& cfg);

    void OnSecdistUpdate(const storages::secdist::SecdistConfig& secdist);

    std::string name_;
    std::string db_name_;
    std::string dbalias_;
    storages::postgres::ClusterSettings initial_settings_;
    storages::postgres::DatabasePtr database_;

    dynamic_config::Source config_source_;

    std::vector<std::unique_ptr<storages::postgres::detail::SvcbDiscovery>> svcb_discovery_;
};

template <>
inline constexpr bool kHasValidate<Postgres> = true;

}  // namespace components

USERVER_NAMESPACE_END
