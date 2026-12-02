#include <userver/dynamic_config/source.hpp>

#include <optional>

#include <dynamic_config/storage_data.hpp>

USERVER_NAMESPACE_BEGIN

namespace dynamic_config {

Source::Source(impl::StorageData& storage)
    : storage_(&storage)
{}

Snapshot Source::GetSnapshot() const { return Snapshot{*storage_}; }

Source::SnapshotEventSource& Source::GetEventChannel() { return storage_->GetChannel(); }

void Source::DoUpdateAndListen(
    utils::ResourceScopeStorage& scopes,
    concurrent::FunctionId id,
    std::string_view name,
    SnapshotEventSource::Function&& func
) {
    storage_->DoUpdateAndListen(scopes, id, name, std::move(func));
}

void Source::DoUpdateAndListen(
    utils::ResourceScopeStorage& scopes,
    concurrent::FunctionId id,
    std::string_view name,
    DiffEventSource::Function&& func
) {
    storage_->DoUpdateAndListen(scopes, id, name, std::move(func));
}

}  // namespace dynamic_config

USERVER_NAMESPACE_END
