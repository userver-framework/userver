#include <dynamic_config/storage_data.hpp>

#include <mutex>
#include <optional>

#include <userver/dynamic_config/impl/snapshot.hpp>
#include <userver/dynamic_config/snapshot.hpp>
#include <userver/dynamic_config/source.hpp>

USERVER_NAMESPACE_BEGIN

namespace dynamic_config::impl {

StorageData::StorageData(SnapshotData config)
    : config_(std::move(config)),
      snapshot_channel_(
          "dynamic-config-snapshot",
          [&](auto& func) {
              const auto snapshot = GetSnapshot();
              if (!snapshot.GetData().IsEmpty()) {
                  func(snapshot);
              }
          }
      ),
      diff_channel_(
          "dynamic-config-diff",
          [&](auto& func) {
              auto snapshot = GetSnapshot();
              if (snapshot.GetData().IsEmpty()) {
                  return;
              }
              const Diff diff{std::nullopt, std::move(snapshot)};
              func(diff);
          }
      )
{}

StorageData::StorageData()
    : StorageData(SnapshotData{})
{}

rcu::ReadablePtr<SnapshotData> StorageData::Read() const { return config_.Read(); }

void StorageData::Update(SnapshotData config, AfterAssignHook after_assign_hook) {
    std::unique_lock lock(update_mutex_);

    std::optional<Snapshot> previous_config;
    {
        auto current_config = GetSnapshot();
        if (!current_config.GetData().IsEmpty()) {
            previous_config = std::move(current_config);
        }
    }

    config_.Assign(std::move(config));
    after_assign_hook();
    const Diff diff{std::move(previous_config), GetSnapshot()};

    lock.release();
    update_mutex_.unlock_and_lock_shared();
    std::shared_lock tmp_lock{update_mutex_, std::adopt_lock};

    diff_channel_.SendEvent(diff);
    snapshot_channel_.SendEvent(GetSnapshot());
}

StorageData::SnapshotChannel& StorageData::GetChannel() { return snapshot_channel_; }

StorageData::DiffChannel& StorageData::GetDiffChannel() { return diff_channel_; }

void StorageData::DoUpdateAndListen(
    utils::ResourceScopeStorage& scopes,
    concurrent::FunctionId id,
    std::string_view name,
    SnapshotChannel::Function&& func
) {
    auto updater = [this, func_copy = func] { func_copy(GetSnapshot()); };
    snapshot_channel_.DoUpdateAndListen(scopes, id, name, std::move(func), std::move(updater));
}

void StorageData::DoUpdateAndListen(
    utils::ResourceScopeStorage& scopes,
    concurrent::FunctionId id,
    std::string_view name,
    DiffChannel::Function&& func
) {
    auto updater = [this, func_copy = func] {
        std::shared_lock lock(update_mutex_);
        const Diff diff{std::nullopt, GetSnapshot()};
        func_copy(diff);
    };
    diff_channel_.DoUpdateAndListen(scopes, id, name, std::move(func), std::move(updater));
}

}  // namespace dynamic_config::impl

USERVER_NAMESPACE_END
