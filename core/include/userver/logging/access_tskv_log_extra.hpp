#pragma once

/// @file userver/logging/access_tskv_log_extra.hpp
/// @brief @copybrief logging::AccessTskvLogExtra

#include <bitset>
#include <cstddef>
#include <string>
#include <string_view>

#include <userver/logging/access_tskv_log_key.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/impl/internal_tag.hpp>

USERVER_NAMESPACE_BEGIN

namespace logging {

/// @brief Additional fields for one access-tskv log record.
class AccessTskvLogExtra final {
public:
    static constexpr std::size_t kMaxFields = 128;

    AccessTskvLogExtra() = default;

    AccessTskvLogExtra(const AccessTskvLogExtra&) = default;
    AccessTskvLogExtra(AccessTskvLogExtra&& other) noexcept;
    AccessTskvLogExtra& operator=(const AccessTskvLogExtra&) = default;
    AccessTskvLogExtra& operator=(AccessTskvLogExtra&& other) noexcept;
    ~AccessTskvLogExtra() = default;

    /// Adds a configured field once; repeated and unknown keys are ignored.
    void AddField(const AccessTskvLogKey& key, std::string_view value);

    /// Whether the field has already been added.
    [[nodiscard]] bool HasField(const AccessTskvLogKey& key) const {
        if (key.IsUnknown()) {
            return false;
        }

        const auto index = key.GetFieldIndex(utils::impl::InternalTag{});
        UASSERT(index < kMaxFields);
        return fields_.test(index);
    }

    /// @cond
    [[nodiscard]] const std::string& GetString(utils::impl::InternalTag) const noexcept { return data_; }
    /// @endcond

private:
    std::string data_;
    std::bitset<kMaxFields> fields_;
};

}  // namespace logging

USERVER_NAMESPACE_END
