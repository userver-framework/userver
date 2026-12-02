#pragma once

#include <memory>
#include <string>

#include <userver/dynamic_config/source.hpp>

#include <storages/mongo/congestion_control/limiter.hpp>
#include <storages/mongo/congestion_control/sensor.hpp>
#include <storages/mongo/stats.hpp>

#include <userver/congestion_control/controllers/linear.hpp>
#include <userver/storages/mongo/pool_config.hpp>
#include <userver/utils/resource_scopes_fwd.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::mongo::impl {

class PoolImpl {
public:
    PoolImpl(PoolImpl&&) = delete;
    PoolImpl& operator=(PoolImpl&&) = delete;
    virtual ~PoolImpl() = default;

    const std::string& Id() const;
    const stats::PoolStatistics& GetStatistics() const;
    stats::PoolStatistics& GetStatistics();
    dynamic_config::Snapshot GetConfig() const;
    StatsVerbosity GetStatsVerbosity() const;

    virtual void Ping() = 0;

    virtual size_t InUseApprox() const = 0;
    virtual size_t SizeApprox() const = 0;
    virtual size_t MaxSize() const = 0;
    virtual const stats::ApmStats& GetApmStats() const = 0;
    virtual void SetMaxSize(size_t max_size) = 0;

    virtual void SetPoolSettings(const PoolSettings& pool_settings) = 0;

    // Cannot be called in parallel
    virtual void SetConnectionString(const std::string& connection_string) = 0;

protected:
    PoolImpl(
        utils::ResourceScopeStorage& scopes,
        std::string&& id,
        const PoolConfig& static_config,
        dynamic_config::Source config_source
    );

    // Must not be called from PoolImpl's constructor: UpdateAndListen runs
    // OnConfigUpdate synchronously, and that dispatches to virtual SetPoolSettings.
    void SubscribeToConfig(utils::ResourceScopeStorage& scopes);

private:
    void OnConfigUpdate(const dynamic_config::Snapshot& config);

    const std::string id_;
    const PoolConfig::PoolSettingsSource pool_settings_source_;
    const PoolSettings static_pool_settings_;
    bool dynamic_pool_settings_applied_{false};
    const StatsVerbosity stats_verbosity_;
    dynamic_config::Source config_source_;
    stats::PoolStatistics statistics_;

    // congestion control stuff
    cc::Sensor cc_sensor_;
    cc::Limiter cc_limiter_;
    congestion_control::v2::LinearController cc_controller_;
};

using PoolImplPtr = std::shared_ptr<PoolImpl>;

}  // namespace storages::mongo::impl

USERVER_NAMESPACE_END
