#include <userver/storages/mongo/multi_mongo.hpp>

#include <mutex>

#include <userver/storages/mongo/exception.hpp>
#include <userver/storages/secdist/exceptions.hpp>
#include <userver/storages/secdist/secdist.hpp>
#include <userver/utils/statistics/writer.hpp>

#include <storages/mongo/mongo_secdist.hpp>

#include <dynamic_config/variables/MONGO_CONNECTION_POOL_SETTINGS.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::mongo {

MultiMongo::PoolSet::PoolSet(MultiMongo& target)
    : target_(&target),
      pool_map_ptr_(std::make_shared<PoolMap>())
{}

MultiMongo::PoolSet::PoolSet(const PoolSet& other) { *this = other; }

MultiMongo::PoolSet::PoolSet(PoolSet&&) noexcept = default;

MultiMongo::PoolSet& MultiMongo::PoolSet::operator=(const PoolSet& rhs) {
    if (this == &rhs) {
        return *this;
    }

    target_ = rhs.target_;
    pool_map_ptr_ = std::make_shared<PoolMap>(*rhs.pool_map_ptr_);
    return *this;
}

MultiMongo::PoolSet& MultiMongo::PoolSet::operator=(PoolSet&&) noexcept = default;

void MultiMongo::PoolSet::AddExistingPools() {
    const auto pool_map = target_->pool_map_.Read();
    pool_map_ptr_->insert(pool_map->begin(), pool_map->end());
}

void MultiMongo::PoolSet::AddPool(std::string dbalias) {
    auto pool_ptr = target_->FindPool(dbalias);

    if (!pool_ptr) {
        auto pool_config = target_->pool_config_;
        pool_config.pool_settings_source = PoolConfig::PoolSettingsSource::kExternal;
        {
            const std::lock_guard lock(target_->pool_settings_mutex_);
            pool_config.pool_settings = target_->current_pool_settings_;
        }

        pool_ptr = std::make_shared<storages::mongo::Pool>(
            target_->name_ + ':' + dbalias,
            secdist::GetSecdistConnectionString(target_->secdist_, dbalias),
            pool_config,
            target_->dns_resolver_,
            target_->config_source_
        );
    }

    pool_map_ptr_->emplace(std::move(dbalias), std::move(pool_ptr));
}

bool MultiMongo::PoolSet::RemovePool(const std::string& dbalias) {
    if (const auto it = pool_map_ptr_->find(dbalias); it != pool_map_ptr_->end()) {
        pool_map_ptr_->erase(it);
        return true;
    }
    return false;
}

void MultiMongo::PoolSet::Activate() {
    // A prepared pool is not visible to OnConfigUpdate until activation.
    // Preserve congestion-control limits of already active pools.
    const std::lock_guard lock(target_->pool_settings_mutex_);
    {
        const auto active_pools = target_->pool_map_.Read();
        for (const auto& [alias, pool] : *pool_map_ptr_) {
            const auto it = active_pools->find(alias);
            if (it == active_pools->end() || it->second != pool) {
                pool->SetPoolSettings(target_->current_pool_settings_);
            }
        }
    }
    target_->pool_map_.Assign(*pool_map_ptr_);
}

MultiMongo::MultiMongo(
    utils::ResourceScopeStorage& scopes,
    std::string name,
    storages::secdist::Secdist& secdist,
    storages::mongo::PoolConfig pool_config,
    clients::dns::Resolver* dns_resolver,
    dynamic_config::Source config_source
)
    : name_(std::move(name)),
      secdist_(secdist),
      config_source_(config_source),
      pool_config_(std::move(pool_config)),
      dns_resolver_(dns_resolver),
      current_pool_settings_(pool_config_.pool_settings)
{
    config_source_.UpdateAndListen(scopes, this, "multi_mongo", &MultiMongo::OnConfigUpdate);
    secdist.UpdateAndListen(scopes, this, "multi_mongo", &MultiMongo::OnSecdistUpdate);
}

storages::mongo::PoolPtr MultiMongo::GetPool(const std::string& dbalias) const {
    auto pool_ptr = FindPool(dbalias);
    if (!pool_ptr) {
        throw storages::mongo::PoolNotFoundException("pool ") << dbalias << " is not in the working set";
    }
    return pool_ptr;
}

void MultiMongo::AddPool(std::string dbalias) {
    auto set = NewPoolSet();
    set.AddExistingPools();
    set.AddPool(std::move(dbalias));
    set.Activate();
}

bool MultiMongo::RemovePool(const std::string& dbalias) {
    if (!FindPool(dbalias)) {
        return false;
    }

    auto set = NewPoolSet();
    set.AddExistingPools();
    if (set.RemovePool(dbalias)) {
        set.Activate();
        return true;
    }
    return false;
}

MultiMongo::PoolSet MultiMongo::NewPoolSet() { return PoolSet(*this); }

void DumpMetric(utils::statistics::Writer& writer, const MultiMongo& multi_mongo) {
    const auto pool_map = multi_mongo.pool_map_.Read();
    for (const auto& [dbalias, pool] : *pool_map) {
        UASSERT(pool);
        writer.ValueWithLabels(*pool, {"mongo_database", dbalias});
    }
}

void MultiMongo::OnConfigUpdate(const dynamic_config::Snapshot& config) {
    auto ps = pool_config_.pool_settings;
    const auto new_pool_settings = config[::dynamic_config::MONGO_CONNECTION_POOL_SETTINGS].GetOptional(name_);
    if (new_pool_settings.has_value()) {
        ps.max_size = new_pool_settings->max_size;
        ps.idle_limit = new_pool_settings->idle_limit;
        ps.initial_size = new_pool_settings->initial_size;
        ps.connecting_limit = new_pool_settings->connecting_limit;
        ps.max_connection_lifetime = new_pool_settings->max_connection_lifetime;
    }
    ps.Validate(name_);

    const std::lock_guard lock(pool_settings_mutex_);
    if (!new_pool_settings && !dynamic_pool_settings_applied_) {
        return;
    }
    dynamic_pool_settings_applied_ = new_pool_settings.has_value();
    current_pool_settings_ = ps;
    const auto pool_map = pool_map_.Read();
    for (const auto& [_, pool] : *pool_map) {
        UASSERT(pool);
        pool->SetPoolSettings(ps);
    }
}

storages::mongo::PoolPtr MultiMongo::FindPool(const std::string& dbalias) const {
    const auto pool_map = pool_map_.Read();
    const auto it = pool_map->find(dbalias);
    if (it == pool_map->end()) {
        return {};
    }
    return it->second;
}

void MultiMongo::OnSecdistUpdate(const storages::secdist::SecdistConfig& secdist) {
    const auto pool_map = pool_map_.Read();
    for (const auto& [dbalias, pool] : *pool_map) {
        auto conn_string = secdist::GetSecdistConnectionString(secdist, dbalias);
        pool->SetConnectionString(conn_string);
    }
}

}  // namespace storages::mongo

USERVER_NAMESPACE_END
