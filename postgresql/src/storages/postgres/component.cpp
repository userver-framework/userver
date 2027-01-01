#include <userver/storages/postgres/component.hpp>

#include <optional>
#include <string_view>

#include <storages/postgres/default_command_controls.hpp>
#include <storages/postgres/detail/connection.hpp>
#include <storages/postgres/detail/svcb_discovery.hpp>
#include <storages/postgres/postgres_config.hpp>
#include <storages/postgres/postgres_secdist.hpp>
#include <userver/clients/dns/resolver_utils.hpp>
#include <userver/components/component.hpp>
#include <userver/components/statistics_storage.hpp>
#include <userver/dynamic_config/storage/component.hpp>
#include <userver/engine/task/task_processor_fwd.hpp>
#include <userver/error_injection/settings.hpp>
#include <userver/logging/log.hpp>
#include <userver/storages/postgres/cluster.hpp>
#include <userver/storages/postgres/cluster_types.hpp>
#include <userver/storages/postgres/dsn.hpp>
#include <userver/storages/postgres/exceptions.hpp>
#include <userver/storages/postgres/statistics.hpp>
#include <userver/storages/secdist/component.hpp>
#include <userver/storages/secdist/exceptions.hpp>
#include <userver/testsuite/postgres_control.hpp>
#include <userver/testsuite/tasks.hpp>
#include <userver/testsuite/testsuite_support.hpp>
#include <userver/utils/enumerate.hpp>
#include <userver/yaml_config/merge_schemas.hpp>

#include <dynamic_config/variables/POSTGRES_RTT_THRESHOLD_ENABLED.hpp>

#ifndef ARCADIA_ROOT
#include "generated/src/storages/postgres/component.yaml.hpp"  // Y_IGNORE
#endif

USERVER_NAMESPACE_BEGIN

namespace components {
namespace {

constexpr auto kStatisticsName = "postgresql";

storages::postgres::ConnlimitMode ParseConnlimitMode(std::string_view value) {
    if (value == "manual") {
        return storages::postgres::ConnlimitMode::kManual;
    }
    if (value == "auto") {
        return storages::postgres::ConnlimitMode::kAuto;
    }

    UINVARIANT(false, std::string("Unknown connlimit mode: ").append(value));
}

template <typename T>
void MergeField(T& field, const std::optional<T>& opt) {
    if (opt) {
        field = *opt;
    }
}

void MergeConnectionSettings(
    std::optional<storages::postgres::ConnectionSettingsDynamic>&& dynamic_settings_opt,
    storages::postgres::ConnectionSettings& static_settings
) {
    if (dynamic_settings_opt.has_value()) {
        auto& dynamic_settings = *dynamic_settings_opt;
        MergeField(static_settings.prepared_statements, dynamic_settings.prepared_statements);
        MergeField(static_settings.user_types, dynamic_settings.user_types);
        MergeField(static_settings.max_prepared_cache_size, dynamic_settings.max_prepared_cache_size);
        MergeField(static_settings.ignore_unused_query_params, dynamic_settings.ignore_unused_query_params);
        MergeField(static_settings.recent_errors_threshold, dynamic_settings.recent_errors_threshold);
        MergeField(static_settings.discard_on_connect, dynamic_settings.discard_on_connect);
        MergeField(static_settings.deadline_propagation_enabled, dynamic_settings.deadline_propagation_enabled);
        MergeField(static_settings.pooler_mode, dynamic_settings.pooler_mode);
        if (const auto max_ttl = dynamic_settings.max_ttl; max_ttl) {
            static_settings.max_ttl = *max_ttl;
        }
    }
}

}  // namespace

Postgres::Postgres(const ComponentConfig& config, const ComponentContext& context)
    : ComponentBase(config, context),
      name_{config["name_alias"].As<std::string>(config.Name())},
      database_{std::make_shared<storages::postgres::Database>()},
      config_source_{context.FindComponent<DynamicConfig>().GetSource()}
{
    storages::postgres::LogRegisteredTypesOnce();

    namespace pg = storages::postgres;

    const auto initial_config = config_source_.GetSnapshot();
    const auto& pg_config = initial_config[storages::postgres::kConfig];

    const auto dbalias = config["dbalias"].As<std::string>("");

    std::vector<pg::DsnList> cluster_desc;
    if (dbalias.empty()) {
        const pg::Dsn dsn{config["dbconnection"].As<std::string>()};
        const auto options = pg::OptionsFromDsn(dsn);
        db_name_ = options.dbname;
        cluster_desc.push_back(pg::SplitByHost(dsn));
    } else {
        try {
            auto& secdist = context.FindComponent<Secdist>();
            cluster_desc = secdist.Get().Get<pg::secdist::PostgresSettings>().GetShardedClusterDescription(dbalias);
            db_name_ = dbalias;
            dbalias_ = dbalias;
        } catch (const storages::secdist::SecdistError& ex) {
            LOG_ERROR() << "Failed to load Postgres config for dbalias " << dbalias << ": " << ex;
            throw;
        }
    }

    const auto monitoring_dbalias = config["monitoring-dbalias"].As<std::string>("");
    if (!monitoring_dbalias.empty()) {
        db_name_ = monitoring_dbalias;
    }

    initial_settings_.init_mode =
        config["sync-start"].As<bool>(true)
            ? storages::postgres::InitMode::kSync
            : storages::postgres::InitMode::kAsync;
    initial_settings_.db_name = db_name_;
    initial_settings_.connlimit_mode = ParseConnlimitMode(config["connlimit_mode"].As<std::string>("auto"));

    initial_settings_.topology_settings = config.As<storages::postgres::TopologySettings>();
    initial_settings_.topology_settings
        .rtt_threshold_enabled = initial_config[::dynamic_config::POSTGRES_RTT_THRESHOLD_ENABLED];

    initial_settings_.pool_settings = config.As<storages::postgres::PoolSettings>();
    storages::postgres::MergePoolSettings(pg_config.pool_settings.GetOptional(name_), initial_settings_.pool_settings);

    initial_settings_.conn_settings = config.As<storages::postgres::ConnectionSettings>();
    MergeConnectionSettings(pg_config.connection_settings.GetOptional(name_), initial_settings_.conn_settings);

    initial_settings_.conn_settings.statement_log_mode =
        config["statement-log-mode"].As<storages::postgres::ConnectionSettings::StatementLogMode>();

    initial_settings_.statement_metrics_settings =
        pg_config.statement_metrics_settings.GetOptional(name_)
            .value_or(config.As<storages::postgres::StatementMetricsSettings>());

    const auto task_processor_name = config["blocking_task_processor"].As<std::optional<std::string>>();
    auto& bg_task_processor =
        task_processor_name
            ? context.GetTaskProcessor(*task_processor_name)
            : engine::current_task::GetBlockingTaskProcessor();

    error_injection::Settings ei_settings;
    auto ei_settings_opt = config["error-injection"].As<std::optional<error_injection::Settings>>();
    if (ei_settings_opt) {
        ei_settings = *ei_settings_opt;
    }

    utils::statistics::RegisterWriterScope(context, kStatisticsName, [this](utils::statistics::Writer& writer) {
        ExtendStatistics(writer);
    });

    // Start all clusters here
    LOG_DEBUG() << "Start " << cluster_desc.size() << " shards for " << db_name_;

    const auto& testsuite_pg_ctl = context.FindComponent<components::TestsuiteSupport>().GetPostgresControl();
    auto& testsuite_tasks = testsuite::GetTestsuiteTasks(context);

    auto* resolver = clients::dns::GetResolverPtr(config, context);
    const auto svcb_from_dsn = config["dns-svcb"].As<bool>(false);
    const auto svcb_names = config["dns-svcb-names"].As<std::vector<std::string>>({});
    const bool use_svcb = svcb_from_dsn || !svcb_names.empty();
    if (svcb_from_dsn && !svcb_names.empty()) {
        throw clients::dns::InvalidConfigException{"Use either dns-svcb or dns-svcb-names, not both"};
    }
    if (use_svcb && !resolver) {
        throw clients::dns::InvalidConfigException{"PostgreSQL SVCB discovery requires dns_resolver: async"};
    }
    if (!svcb_names.empty() && svcb_names.size() != cluster_desc.size()) {
        throw clients::dns::InvalidConfigException{"dns-svcb-names requires one name per shard"};
    }
    auto metrics = context.FindComponent<components::StatisticsStorage>().GetMetricsStorage();

    int shard_number = 0;
    for (auto& dsns : cluster_desc) {
        std::unique_ptr<pg::detail::SvcbDiscovery> discovery;
        auto initial_dsns = std::move(dsns);
        if (use_svcb) {
            std::optional<std::string> owner;
            if (!svcb_from_dsn) {
                owner = svcb_names[shard_number];
            }
            discovery = std::make_unique<pg::detail::SvcbDiscovery>(
                std::move(owner),
                std::move(initial_dsns),
                *resolver,
                pg::detail::SvcbDiscovery::Apply{}
            );
            initial_dsns = discovery->Prepare();
        }
        auto cluster = std::make_shared<pg::Cluster>(
            std::move(initial_dsns),
            resolver,
            bg_task_processor,
            initial_settings_,
            storages::postgres::DefaultCommandControls{
                pg_config.default_command_control,
                pg_config.handlers_command_control,
                pg_config.queries_command_control
            },
            testsuite_pg_ctl,
            ei_settings,
            testsuite_tasks,
            config_source_,
            metrics,
            shard_number++,
            discovery ? discovery->GetAddressHints() : nullptr
        );
        database_->clusters_.push_back(cluster);
        if (discovery) {
            svcb_discovery_.push_back(std::move(discovery));
        }
    }
    // No discovery callback may run while the cluster vector is being built.
    for (std::size_t shard = 0; shard < svcb_discovery_.size(); ++shard) {
        svcb_discovery_[shard]->Start(
            name_ + "/svcb/" + std::to_string(shard),
            [cluster = database_->clusters_[shard]](const pg::DsnList& updated) { cluster->SetDsnList(updated); }
        );
    }

    config_source_.UpdateAndListen(context.Scopes(), this, "postgres", &Postgres::OnConfigUpdate);
    if (!dbalias_.empty()) {
        auto& secdist = context.FindComponent<Secdist>();
        secdist.GetStorage().UpdateAndListen(context.Scopes(), this, db_name_, &Postgres::OnSecdistUpdate);
    }

    LOG_DEBUG() << "Component ready";
}

Postgres::~Postgres() = default;

storages::postgres::ClusterPtr Postgres::GetCluster() const { return database_->GetCluster(); }

storages::postgres::ClusterPtr Postgres::GetClusterForShard(size_t shard) const {
    return database_->GetClusterForShard(shard);
}

size_t Postgres::GetShardCount() const { return database_->GetShardCount(); }

void Postgres::ExtendStatistics(utils::statistics::Writer& writer) {
    for (const auto& [i, cluster] : utils::enumerate(database_->clusters_)) {
        if (cluster) {
            const auto shard_name = "shard_" + std::to_string(i);
            writer.ValueWithLabels(
                *cluster->GetStatistics(),
                {{"postgresql_database", db_name_}, {"postgresql_database_shard", shard_name}}
            );
        }
    }
}

void Postgres::OnConfigUpdate(const dynamic_config::Snapshot& cfg) {
    const auto& pg_config = cfg[storages::postgres::kConfig];
    auto pool_settings = initial_settings_.pool_settings;
    storages::postgres::MergePoolSettings(pg_config.pool_settings.GetOptional(name_), pool_settings);
    auto topology_settings = pg_config.topology_settings.GetOptional(name_).value_or(initial_settings_.topology_settings
    );
    topology_settings.rtt_threshold_enabled = cfg[::dynamic_config::POSTGRES_RTT_THRESHOLD_ENABLED];

    auto connection_settings = initial_settings_.conn_settings;
    MergeConnectionSettings(pg_config.connection_settings.GetOptional(name_), connection_settings);

    const auto statement_metrics_settings =
        pg_config.statement_metrics_settings.GetOptional(name_).value_or(initial_settings_.statement_metrics_settings);

    for (const auto& cluster : database_->clusters_) {
        cluster->ApplyGlobalCommandControlUpdate(pg_config.default_command_control);
        cluster->SetHandlersCommandControl(pg_config.handlers_command_control);
        cluster->SetQueriesCommandControl(pg_config.queries_command_control);
        cluster->SetPoolSettings(pool_settings);
        cluster->SetTopologySettings(topology_settings);
        cluster->SetConnectionSettings(connection_settings);
        cluster->SetStatementMetricsSettings(statement_metrics_settings);
    }
}

void Postgres::OnSecdistUpdate(const storages::secdist::SecdistConfig& secdist) {
    const auto& cluster_desc =
        secdist.Get<storages::postgres::secdist::PostgresSettings>().GetShardedClusterDescription(dbalias_);
    if (svcb_discovery_.empty()) {
        database_->UpdateClusterDescription(cluster_desc);
    } else {
        if (cluster_desc.size() != svcb_discovery_.size()) {
            throw clients::dns::InvalidConfigException{"Cannot change the shard count with SVCB discovery enabled"};
        }
        for (const auto& [shard, dsns] : utils::enumerate(cluster_desc)) {
            svcb_discovery_[shard]->UpdateBootstrap(dsns);
        }
    }

    auto snapshot = config_source_.GetSnapshot();
    OnConfigUpdate(snapshot);
}

yaml_config::Schema Postgres::GetStaticConfigSchema() {
    return yaml_config::MergeSchemasFromResource<ComponentBase>("src/storages/postgres/component.yaml");
}

}  // namespace components

USERVER_NAMESPACE_END
