#pragma once

/// @file userver/logging/access_tskv_log_key.hpp
/// @brief @copybrief logging::AccessTskvLogKey

#include <cstddef>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

#include <userver/utils/impl/internal_tag.hpp>

USERVER_NAMESPACE_BEGIN

namespace logging {

/// @brief An opaque key for an access-tskv log field.
/// Obtain configured keys at component startup. After a move to another object, the source key is unknown.
class AccessTskvLogKey final {
public:
    /// @cond
    AccessTskvLogKey(utils::impl::InternalTag, std::string_view field_name, std::size_t field_index);
    /// @endcond

    AccessTskvLogKey(const AccessTskvLogKey&) = default;
    AccessTskvLogKey(AccessTskvLogKey&& other) noexcept;
    AccessTskvLogKey& operator=(const AccessTskvLogKey&) = default;
    AccessTskvLogKey& operator=(AccessTskvLogKey&& other) noexcept {
        if (this != &other) {
            escaped_field_name_ = std::move(other.escaped_field_name_);
            field_index_ = std::exchange(other.field_index_, kUnknownIndex);
        }

        return *this;
    }
    ~AccessTskvLogKey() = default;

    /// @brief Creates a key for the named field without a registry.
    /// @ref logging::AccessTskvLogExtra::AddField ignores this key.
    [[nodiscard]] static AccessTskvLogKey CreateUnknown(std::string_view field_name);

    /// @brief Whether the key identifies no configured field.
    bool IsUnknown() const noexcept { return field_index_ == kUnknownIndex; }

    /// @cond
    // Includes the leading tab separator and the trailing '='.
    const std::string& GetEscapedFieldName(utils::impl::InternalTag) const noexcept { return escaped_field_name_; }

    std::size_t GetFieldIndex(utils::impl::InternalTag) const noexcept { return field_index_; }
    /// @endcond

private:
    static constexpr std::size_t kUnknownIndex = std::numeric_limits<std::size_t>::max();

    std::string escaped_field_name_;
    std::size_t field_index_;
};

}  // namespace logging

USERVER_NAMESPACE_END
