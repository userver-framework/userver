#pragma once

/// @file userver/utils/open_enum.hpp
/// @brief @copybrief utils::OpenEnum
/// @ingroup userver_universal

#include <compare>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <fmt/format.h>

#include <userver/compiler/impl/lifetime.hpp>

USERVER_NAMESPACE_BEGIN

namespace chaotic::convert {
template <typename T>
struct To;
}  // namespace chaotic::convert

namespace utils {

/// @brief A wire string with a set of named values. The enum supplies
/// ToString and TryConvert by argument-dependent lookup.
template <typename Enum>
class OpenEnum {
public:
    using Known = Enum;

    /// Constructs an empty string.
    OpenEnum() = default;

    /// Stores the complete wire value, including values introduced by newer producers.
    explicit OpenEnum(std::string value) noexcept
        : value_(std::move(value))
    {}

    /// Constructs the wire value of a named enumerator.
    explicit(false) OpenEnum(Known value)
        : value_(ToString(value))
    {}

    /// Borrows the wire value for the lifetime of this object.
    std::string_view RawView() const noexcept USERVER_IMPL_LIFETIME_BOUND { return value_; }

    /// Returns an owning copy of the wire value.
    std::string RawCopy() const& { return value_; }

    /// Moves an unknown wire string out of the object. Returning a known value may allocate.
    std::string RawCopy() && { return std::move(value_); }

    /// Returns the named enumerator when the schema declares this string.
    std::optional<Known> TryKnown() const noexcept { return TryConvert(RawView(), chaotic::convert::To<Known>{}); }

    /// Compares the complete wire strings, including unknown values.
    auto operator<=>(const OpenEnum&) const = default;

private:
    std::string value_;
};

template <typename Enum>
std::string ToString(const OpenEnum<Enum>& value) {
    return value.RawCopy();
}

template <typename Enum>
std::string_view ToStringView(const OpenEnum<Enum>& value USERVER_IMPL_LIFETIME_BOUND) noexcept {
    return value.RawView();
}

}  // namespace utils

USERVER_NAMESPACE_END

template <typename Enum>
struct std::hash<USERVER_NAMESPACE::utils::OpenEnum<Enum>> {
    std::size_t operator()(const USERVER_NAMESPACE::utils::OpenEnum<Enum>& value) const noexcept {
        return std::hash<std::string_view>{}(value.RawView());
    }
};

template <typename Enum>
struct fmt::formatter<USERVER_NAMESPACE::utils::OpenEnum<Enum>> : fmt::formatter<std::string_view> {
    template <typename FormatContext>
    auto format(const USERVER_NAMESPACE::utils::OpenEnum<Enum>& value, FormatContext& ctx) const {
        return fmt::formatter<std::string_view>::format(value.RawView(), ctx);
    }
};
