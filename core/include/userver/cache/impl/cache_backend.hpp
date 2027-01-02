#pragma once

/// @file userver/cache/impl/cache_backend.hpp
/// @brief Internal contracts used by cache backends.

#include <concepts>
#include <cstddef>
#include <memory>
#include <optional>
#include <utility>

#include <userver/dump/dumper.hpp>
#include <userver/dump/operations.hpp>

USERVER_NAMESPACE_BEGIN

namespace cache::impl {

struct AlwaysAdmitPolicy final {};
struct LruEvictionPolicy final {};
struct SynchronousProcessingModel final {};
struct BufferedProcessingModel final {};

/// Describes the parts that a cache backend composes.
template <typename StorageType, typename AdmissionPolicyType, typename EvictionPolicyType, typename ProcessingModelType>
struct CacheBackendComponents final {
    using Storage = StorageType;
    using AdmissionPolicy = AdmissionPolicyType;
    using EvictionPolicy = EvictionPolicyType;
    using ProcessingModel = ProcessingModelType;
};

/// Identifies the parts that a cache backend composes.
template <typename Backend>
concept CacheBackendDescriptor =
    requires {
        typename Backend::Components;
        typename Backend::Components::Storage;
        typename Backend::Components::AdmissionPolicy;
        typename Backend::Components::EvictionPolicy;
        typename Backend::Components::ProcessingModel;
    } &&
    (std::same_as<typename Backend::Components::ProcessingModel, SynchronousProcessingModel> ||
     std::same_as<typename Backend::Components::ProcessingModel, BufferedProcessingModel>);

/// The synchronous API required by the existing expirable cache facade.
template <typename Backend, typename Key, typename StoredValue, typename Hash, typename Equal>
concept CacheBackend =
    CacheBackendDescriptor<Backend> &&
    std::same_as<typename Backend::Components::ProcessingModel, SynchronousProcessingModel> &&
    std::constructible_from<Backend, std::size_t, std::size_t, const Hash&, const Equal&> &&
    requires(Backend& backend, const Key& key, StoredValue value, std::size_t capacity) {
        typename Backend::KeyLock;

        { backend.LockKey(key) } -> std::same_as<typename Backend::KeyLock>;
        { backend.Get(key) } -> std::same_as<std::optional<StoredValue>>;
        { backend.Put(key, std::move(value)) } -> std::same_as<void>;
        { backend.Invalidate() } -> std::same_as<void>;
        { backend.InvalidateByKey(key) } -> std::same_as<void>;
        { backend.GetSize() } -> std::convertible_to<std::size_t>;
        { backend.UpdateWaySize(capacity) } -> std::same_as<void>;
    };

/// The initial lifecycle contract for a buffered cache backend.
///
/// This contract is separate from `CacheBackend`: the existing expirable
/// cache assumes that writes are immediately visible and that per-key locks
/// serialize updates. A buffered facade can use this contract without those
/// assumptions.
template <typename Backend, typename Key, typename StoredValue>
concept BufferedCacheBackend =
    CacheBackendDescriptor<Backend> &&
    std::same_as<typename Backend::Components::ProcessingModel, BufferedProcessingModel> &&
    requires(Backend& backend, const Key& key, StoredValue value) {
        { backend.Get(key) } -> std::same_as<std::optional<StoredValue>>;
        { backend.Set(key, std::move(value)) } -> std::same_as<bool>;
        { backend.InvalidateByKey(key) } -> std::same_as<bool>;
        { backend.Wait() } -> std::same_as<void>;
        { backend.Close() } -> std::same_as<void>;
    };

/// Optional capabilities used by cache dump integration.
template <typename Backend>
concept DumpableCacheBackend =
    requires(Backend& backend, dump::Writer& writer, dump::Reader& reader, std::shared_ptr<dump::Dumper> dumper) {
        { backend.Write(writer) } -> std::same_as<void>;
        { backend.Read(reader) } -> std::same_as<void>;
        { backend.SetDumper(std::move(dumper)) } -> std::same_as<void>;
    };

}  // namespace cache::impl

USERVER_NAMESPACE_END
