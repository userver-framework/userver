#pragma once

#include "enum_fwd.hpp"

#include <fmt/core.h>
#include <optional>
#include <string>
#include <userver/chaotic/io/userver/utils/open_enum.hpp>
#include <userver/chaotic/object.hpp>

#include <userver/chaotic/type_bundle_hpp.hpp>

namespace ns {

struct Enum {
    enum class Foo {
        kOne,
        kTwo,
        kThree,
    };

    static constexpr Foo kFooValues [] = {
        Foo::kOne,
        Foo::kTwo,
        Foo::kThree,
    };

    enum class Fallback {
        kUnknown,
        kOne,
        kTwo,
    };

    static constexpr Fallback kFallbackValues [] = {
        Fallback::kUnknown,
        Fallback::kOne,
        Fallback::kTwo,
    };

    enum class Open {
        kOrder,
        kShipment,
    };

    static constexpr Open kOpenValues [] = {
        Open::kOrder,
        Open::kShipment,
    };

    std::optional<::ns::Enum::Foo> foo{};
    std::optional<::ns::Enum::Fallback> fallback{};
    std::optional<USERVER_NAMESPACE::utils::OpenEnum<::ns::Enum::Open>> open{};
};

bool operator==(const Enum & lhs,const Enum & rhs);

USERVER_NAMESPACE::logging::LogHelper& operator<<(USERVER_NAMESPACE::logging::LogHelper& lh, const Enum::Foo& value);

USERVER_NAMESPACE::logging::LogHelper& operator<<(USERVER_NAMESPACE::logging::LogHelper& lh, const Enum::Fallback& value);

USERVER_NAMESPACE::logging::LogHelper& operator<<(USERVER_NAMESPACE::logging::LogHelper& lh, const Enum::Open& value);

USERVER_NAMESPACE::logging::LogHelper& operator<<(USERVER_NAMESPACE::logging::LogHelper& lh, const Enum& value);

Enum::Foo Parse(
    USERVER_NAMESPACE::formats::json::Value json,
    USERVER_NAMESPACE::formats::parse::To<Enum::Foo>);

Enum::Fallback Parse(
    USERVER_NAMESPACE::formats::json::Value json,
    USERVER_NAMESPACE::formats::parse::To<Enum::Fallback>);

Enum::Open Parse(
    USERVER_NAMESPACE::formats::json::Value json,
    USERVER_NAMESPACE::formats::parse::To<Enum::Open>);

Enum Parse(
    USERVER_NAMESPACE::formats::json::Value json,
    USERVER_NAMESPACE::formats::parse::To<Enum>);

Enum::Foo Parse(
    USERVER_NAMESPACE::formats::yaml::Value json,
    USERVER_NAMESPACE::formats::parse::To<Enum::Foo>);

Enum::Fallback Parse(
    USERVER_NAMESPACE::formats::yaml::Value json,
    USERVER_NAMESPACE::formats::parse::To<Enum::Fallback>);

Enum::Open Parse(
    USERVER_NAMESPACE::formats::yaml::Value json,
    USERVER_NAMESPACE::formats::parse::To<Enum::Open>);

Enum Parse(
    USERVER_NAMESPACE::formats::yaml::Value json,
    USERVER_NAMESPACE::formats::parse::To<Enum>);

Enum::Foo Parse(
    USERVER_NAMESPACE::yaml_config::Value json,
    USERVER_NAMESPACE::formats::parse::To<Enum::Foo>);

Enum::Fallback Parse(
    USERVER_NAMESPACE::yaml_config::Value json,
    USERVER_NAMESPACE::formats::parse::To<Enum::Fallback>);

Enum::Open Parse(
    USERVER_NAMESPACE::yaml_config::Value json,
    USERVER_NAMESPACE::formats::parse::To<Enum::Open>);

Enum Parse(
    USERVER_NAMESPACE::yaml_config::Value json,
    USERVER_NAMESPACE::formats::parse::To<Enum>);

bool MayParseAs(
    const USERVER_NAMESPACE::formats::json::Value& value,
    USERVER_NAMESPACE::formats::parse::To<Enum::Foo>);

bool MayParseAs(
    const USERVER_NAMESPACE::formats::json::Value& value,
    USERVER_NAMESPACE::formats::parse::To<Enum::Fallback>);

bool MayParseAs(
    const USERVER_NAMESPACE::formats::json::Value& value,
    USERVER_NAMESPACE::formats::parse::To<Enum::Open>);

bool MayParseAs(
    const USERVER_NAMESPACE::formats::json::Value& value,
    USERVER_NAMESPACE::formats::parse::To<Enum>);

Enum FromJsonString(
    std::string_view json,
    USERVER_NAMESPACE::formats::parse::To<Enum>);

std::string ToJsonString(const Enum& value);

Enum::Foo Convert(
    std::string_view value,
    USERVER_NAMESPACE::chaotic::convert::To<Enum::Foo>);

std::optional<Enum::Foo> TryConvert(
    std::string_view value,
    USERVER_NAMESPACE::chaotic::convert::To<Enum::Foo>) noexcept;

Enum::Foo Parse(
    std::string_view value,
    USERVER_NAMESPACE::formats::parse::To<Enum::Foo>);

Enum::Fallback Convert(
    std::string_view value,
    USERVER_NAMESPACE::chaotic::convert::To<Enum::Fallback>);

std::optional<Enum::Fallback> TryConvert(
    std::string_view value,
    USERVER_NAMESPACE::chaotic::convert::To<Enum::Fallback>) noexcept;

Enum::Fallback Parse(
    std::string_view value,
    USERVER_NAMESPACE::formats::parse::To<Enum::Fallback>);

Enum::Open Convert(
    std::string_view value,
    USERVER_NAMESPACE::chaotic::convert::To<Enum::Open>);

std::optional<Enum::Open> TryConvert(
    std::string_view value,
    USERVER_NAMESPACE::chaotic::convert::To<Enum::Open>) noexcept;

Enum::Open Parse(
    std::string_view value,
    USERVER_NAMESPACE::formats::parse::To<Enum::Open>);

USERVER_NAMESPACE::formats::json::Value Serialize(
    const Enum::Foo& value,
    USERVER_NAMESPACE::formats::serialize::To<USERVER_NAMESPACE::formats::json::Value>);

USERVER_NAMESPACE::formats::json::Value Serialize(
    const Enum::Fallback& value,
    USERVER_NAMESPACE::formats::serialize::To<USERVER_NAMESPACE::formats::json::Value>);

USERVER_NAMESPACE::formats::json::Value Serialize(
    const Enum::Open& value,
    USERVER_NAMESPACE::formats::serialize::To<USERVER_NAMESPACE::formats::json::Value>);

USERVER_NAMESPACE::formats::json::Value Serialize(
    const Enum& value,
    USERVER_NAMESPACE::formats::serialize::To<USERVER_NAMESPACE::formats::json::Value>);

void WriteToStream(
    const Enum::Foo& value,
    USERVER_NAMESPACE::formats::json::StringBuilder& sw);

void WriteToStream(
    const Enum::Fallback& value,
    USERVER_NAMESPACE::formats::json::StringBuilder& sw);

void WriteToStream(
    const Enum::Open& value,
    USERVER_NAMESPACE::formats::json::StringBuilder& sw);

void WriteToStream(
    const Enum& value,
    USERVER_NAMESPACE::formats::json::StringBuilder& sw,
    bool hide_brackets = false,
    std::string_view hide_field_name = {});

std::string ToString(Enum::Foo value);
USERVER_NAMESPACE::utils::StringLiteral ToStringView(Enum::Foo value);

std::string ToString(Enum::Fallback value);
USERVER_NAMESPACE::utils::StringLiteral ToStringView(Enum::Fallback value);

std::string ToString(Enum::Open value);
USERVER_NAMESPACE::utils::StringLiteral ToStringView(Enum::Open value);

}  // namespace ns

template<>
struct fmt::formatter<ns::Enum::Foo> {
    fmt::format_context::iterator format(const ns::Enum::Foo&, fmt::format_context&) const;

    constexpr fmt::format_parse_context::iterator parse(fmt::format_parse_context& ctx) {
        return ctx.begin();
    }
};

template<>
struct fmt::formatter<ns::Enum::Fallback> {
    fmt::format_context::iterator format(const ns::Enum::Fallback&, fmt::format_context&) const;

    constexpr fmt::format_parse_context::iterator parse(fmt::format_parse_context& ctx) {
        return ctx.begin();
    }
};

template<>
struct fmt::formatter<ns::Enum::Open> {
    fmt::format_context::iterator format(const ns::Enum::Open&, fmt::format_context&) const;

    constexpr fmt::format_parse_context::iterator parse(fmt::format_parse_context& ctx) {
        return ctx.begin();
    }
};

