#include <userver/storages/mongo/pool_config.hpp>

#include <cstdint>
#include <limits>
#include <optional>
#include <string>

#include <fmt/format.h>
#include <mongoc/mongoc.h>

#include <userver/components/component.hpp>
#include <userver/formats/json/value.hpp>
#include <userver/formats/parse/common_containers.hpp>
#include <userver/formats/parse/to.hpp>
#include <userver/storages/mongo/exception.hpp>
#include <userver/utils/text.hpp>
#include <userver/utils/trivial_map.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::mongo {
namespace {

bool IsValidAppName(const std::string& app_name) {
    return app_name.size() <= MONGOC_HANDSHAKE_APPNAME_MAX && utils::text::IsCString(app_name) &&
           utils::text::IsUtf8(app_name);
}

void CheckDuration(const std::chrono::milliseconds& timeout, const char* name, const std::string& pool_id) {
    auto timeout_ms = timeout.count();
    if (timeout_ms < 0 || timeout_ms > std::numeric_limits<int32_t>::max()) {
        throw InvalidConfigException("Invalid ") << name << " in " << pool_id << " pool config: " << timeout_ms << "ms";
    }
}

constexpr utils::TrivialBiMap kDriverImplMapping([](auto selector) {
    return selector().Case(PoolConfig::DriverImpl::kMongoCDriver, "mongo-c-driver");
});

constexpr utils::TrivialBiMap kStatsVerbosityMapping([](auto selector) {
    return selector()
        .Case(StatsVerbosity::kTerse, "terse")
        .Case(StatsVerbosity::kFull, "full")
        .Case(StatsVerbosity::kNone, "none");
});

template <typename ConfigType>
PoolSettings ParsePoolSettings(const ConfigType& config) {
    PoolSettings result{};

    result.max_size = config["max_size"].template As<size_t>(result.max_size);
    result.connecting_limit = config["connecting_limit"].template As<size_t>(result.connecting_limit);
    result
        .max_connection_lifetime = config["max_connection_lifetime"].template As<std::optional<std::chrono::seconds>>();

    auto user_idle_limit = config["idle_limit"].template As<std::optional<size_t>>();
    result.idle_limit = user_idle_limit.value_or(std::min(result.idle_limit, result.max_size));

    auto user_initial_size = config["initial_size"].template As<std::optional<size_t>>();
    result.initial_size = user_initial_size.value_or(std::min(result.initial_size, result.idle_limit));

    return result;
}

}  // namespace

PoolSettings Parse(const formats::json::Value& config, formats::parse::To<PoolSettings>) {
    return ParsePoolSettings(config);
}

PoolSettings Parse(const yaml_config::YamlConfig& config, formats::parse::To<PoolSettings>) {
    return ParsePoolSettings(config);
}

static auto Parse(const yaml_config::YamlConfig& config, formats::parse::To<PoolConfig::DriverImpl>) {
    return utils::ParseFromValueString<InvalidConfigException>(config, kDriverImplMapping);
}

static auto Parse(const yaml_config::YamlConfig& config, formats::parse::To<StatsVerbosity>) {
    return utils::ParseFromValueString<InvalidConfigException>(config, kStatsVerbosityMapping);
}

PoolConfig Parse(const yaml_config::YamlConfig& config, formats::parse::To<PoolConfig>) {
    PoolConfig result{};
    result.conn_timeout = config["conn_timeout"].As<std::chrono::milliseconds>(result.conn_timeout);
    result.so_timeout = config["so_timeout"].As<std::chrono::milliseconds>(result.so_timeout);
    result.queue_timeout = config["queue_timeout"].As<std::chrono::milliseconds>(result.queue_timeout);
    result.local_threshold = config["local_threshold"].As<std::optional<std::chrono::milliseconds>>();
    result.maintenance_period = config["maintenance_period"].As<std::chrono::milliseconds>(result.maintenance_period);
    result.app_name = config["appname"].As<std::string>(result.app_name);
    result.max_replication_lag = config["max_replication_lag"].As<std::optional<std::chrono::seconds>>();
    result.driver_impl = config["driver"].As<PoolConfig::DriverImpl>(result.driver_impl);
    result.stats_verbosity = config["stats_verbosity"].As<StatsVerbosity>(result.stats_verbosity);
    result.cc_config = config["congestion_control"].As<congestion_control::v2::LinearController::StaticConfig>();
    result.pool_settings = config.As<PoolSettings>();

    return result;
}

void PoolSettings::Validate(const std::string& pool_id) const {
    if (max_connection_lifetime &&
        (max_connection_lifetime->count() <= 0 || max_connection_lifetime->count() > std::numeric_limits<int32_t>::max()
        ))
    {
        throw InvalidConfigException(fmt::format(
            "max_connection_lifetime must be between 1 and {} seconds in {} pool config",
            std::numeric_limits<int32_t>::max(),
            pool_id
        ));
    }

    if (!max_size) {
        throw InvalidConfigException("invalid max pool size in ") << pool_id << " pool config";
    }

    if (idle_limit > max_size) {
        throw InvalidConfigException("invalid idle connections limit in ") << pool_id << " pool config";
    }

    if (initial_size > idle_limit) {
        throw InvalidConfigException("invalid initial connections count in ") << pool_id << " pool config";
    }

    if (!connecting_limit) {
        throw InvalidConfigException("invalid establishing connections limit in ") << pool_id << " pool config";
    }
}

void PoolConfig::Validate(const std::string& pool_id) const {
    CheckDuration(conn_timeout, "connection timeout", pool_id);
    CheckDuration(so_timeout, "socket timeout", pool_id);
    CheckDuration(queue_timeout, "queue wait timeout", pool_id);
    if (local_threshold) {
        CheckDuration(*local_threshold, "local threshold", pool_id);
    }
    CheckDuration(maintenance_period, "pool maintenance period", pool_id);

    pool_settings.Validate(pool_id);

    if (!IsValidAppName(app_name)) {
        throw InvalidConfigException("Invalid appname in ") << pool_id << " pool config";
    }
}

}  // namespace storages::mongo

USERVER_NAMESPACE_END
