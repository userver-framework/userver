#pragma once

/// @file userver/kv-cache/base_cache.hpp
/// @brief @copybrief kv_cache::BaseCache

USERVER_NAMESPACE_BEGIN

/// @brief Types for local key-value caches.
///
/// @see @ref scripts/docs/en/userver/libraries/kv-cache.md
namespace kv_cache {

/// @ingroup userver_base_classes
///
/// @brief Base class for local key-value caches.
///
/// @tparam Key Type used to identify a cache entry.
/// @tparam Value Type of the cached value.
template <typename Key, typename Value>
class BaseCache {
public:
    virtual ~BaseCache() = default;
};

}  // namespace kv_cache

USERVER_NAMESPACE_END
