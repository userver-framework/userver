#pragma once

/// @file userver/kv-cache/file_cache.hpp
/// @brief @copybrief kv_cache::FileCache

#include <cstddef>
#include <unordered_map>
#include <userver/kv-cache/base_cache.hpp>

USERVER_NAMESPACE_BEGIN

namespace kv_cache {

/// @ingroup userver_containers
///
/// @brief File-backed key-value cache with an in-memory index.
///
/// @tparam Key Key type supported by `std::hash` and `std::equal_to`.
/// @tparam Value Type of the cached value.
template <typename Key, typename Value>
class FileCache final : public BaseCache<Key, Value> {
public:
private:
    /// @brief Byte range of a cached value in the backing file.
    struct IndexEntry {
        std::size_t offset = 0;
        std::size_t size = 0;
    };

    std::unordered_map<Key, IndexEntry> index_;
};

}  // namespace kv_cache

USERVER_NAMESPACE_END
