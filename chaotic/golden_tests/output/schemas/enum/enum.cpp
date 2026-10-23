#include "enum.hpp"

#include <userver/chaotic/type_bundle_cpp.hpp>

#include "enum_parsers.ipp"

#include "enum_sax_parsers.hpp"

namespace ns {

bool MayParseAs(
    const USERVER_NAMESPACE::formats::json::Value& value,
    USERVER_NAMESPACE::formats::parse::To<Enum::Foo>)
{
    return value.IsString() &&
        TryConvert(value.As<std::string>(), USERVER_NAMESPACE::chaotic::convert::To<Enum::Foo>{}).has_value();
}

bool MayParseAs(
    const USERVER_NAMESPACE::formats::json::Value& value,
    USERVER_NAMESPACE::formats::parse::To<Enum::Fallback>)
{
    return value.IsString();
}

bool MayParseAs(
    const USERVER_NAMESPACE::formats::json::Value& value,
    USERVER_NAMESPACE::formats::parse::To<Enum::Open>)
{
    return value.IsString() &&
        TryConvert(value.As<std::string>(), USERVER_NAMESPACE::chaotic::convert::To<Enum::Open>{}).has_value();
}

bool MayParseAs(
    const USERVER_NAMESPACE::formats::json::Value& value,
    USERVER_NAMESPACE::formats::parse::To<Enum>)
{
    if (!value.IsObject() && !value.IsNull()) {
        return false;
    }
    if (const auto field_value = value["foo"];
        !field_value.IsMissing() && !field_value.IsNull() &&
        !USERVER_NAMESPACE::formats::parse::MayParseAs<::ns::Enum::Foo>(field_value)) {
        return false;
    }
    if (const auto field_value = value["fallback"];
        !field_value.IsMissing() && !field_value.IsNull() &&
        !USERVER_NAMESPACE::formats::parse::MayParseAs<::ns::Enum::Fallback>(field_value)) {
        return false;
    }
    if (const auto field_value = value["open"];
        !field_value.IsMissing() && !field_value.IsNull() &&
        !USERVER_NAMESPACE::formats::parse::MayParseAs<USERVER_NAMESPACE::chaotic::Primitive<USERVER_NAMESPACE::utils::OpenEnum<::ns::Enum::Open>>>(field_value)) {
        return false;
    }
    for (auto it = value.begin(), end = value.end(); it != end; ++it) {
        if (!k__ns__Enum_PropertiesNames.Contains(it.GetName())) {
            return false;
        }
    }
    return true;
}

Enum FromJsonString(
    std::string_view json,
    USERVER_NAMESPACE::formats::parse::To<Enum>)
{
    return USERVER_NAMESPACE::formats::json::parser::ParseToType<
        Enum,
        USERVER_NAMESPACE::chaotic::sax::impl::RemoveUserTypeParser<
            USERVER_NAMESPACE::chaotic::sax::Parser<Enum>
        >
    >(json);
}

std::string ToJsonString(const Enum& value) {
    USERVER_NAMESPACE::formats::json::StringBuilder builder;
    WriteToStream(value, builder);
    return builder.GetString();
}

bool operator==(const Enum & lhs,const Enum & rhs) {
    return true
        && lhs.foo == rhs.foo
        && lhs.fallback == rhs.fallback
        && lhs.open == rhs.open
    ;
}

USERVER_NAMESPACE::logging::LogHelper& operator<<(
    USERVER_NAMESPACE::logging::LogHelper& lh,
    const Enum::Foo& value)
{
    return lh << ToStringView(value);
}

USERVER_NAMESPACE::logging::LogHelper& operator<<(
    USERVER_NAMESPACE::logging::LogHelper& lh,
    const Enum::Fallback& value)
{
    return lh << ToStringView(value);
}

USERVER_NAMESPACE::logging::LogHelper& operator<<(
    USERVER_NAMESPACE::logging::LogHelper& lh,
    const Enum::Open& value)
{
    return lh << ToStringView(value);
}

USERVER_NAMESPACE::logging::LogHelper& operator<<(
    USERVER_NAMESPACE::logging::LogHelper& lh,
    const Enum& value)
{
    return lh << ToString(USERVER_NAMESPACE::formats::json::ValueBuilder(value).ExtractValue());
}

Enum::Foo Parse(
    USERVER_NAMESPACE::formats::json::Value json,
    USERVER_NAMESPACE::formats::parse::To<Enum::Foo> to)
{
    return Parse<USERVER_NAMESPACE::formats::json::Value>(json, to);
}

Enum::Fallback Parse(
    USERVER_NAMESPACE::formats::json::Value json,
    USERVER_NAMESPACE::formats::parse::To<Enum::Fallback> to)
{
    return Parse<USERVER_NAMESPACE::formats::json::Value>(json, to);
}

Enum::Open Parse(
    USERVER_NAMESPACE::formats::json::Value json,
    USERVER_NAMESPACE::formats::parse::To<Enum::Open> to)
{
    return Parse<USERVER_NAMESPACE::formats::json::Value>(json, to);
}

Enum Parse(
    USERVER_NAMESPACE::formats::json::Value json,
    USERVER_NAMESPACE::formats::parse::To<Enum> to)
{
    return Parse<USERVER_NAMESPACE::formats::json::Value>(json, to);
}

Enum::Foo Parse(
    USERVER_NAMESPACE::formats::yaml::Value json,
    USERVER_NAMESPACE::formats::parse::To<Enum::Foo> to)
{
    return Parse<USERVER_NAMESPACE::formats::yaml::Value>(json, to);
}

Enum::Fallback Parse(
    USERVER_NAMESPACE::formats::yaml::Value json,
    USERVER_NAMESPACE::formats::parse::To<Enum::Fallback> to)
{
    return Parse<USERVER_NAMESPACE::formats::yaml::Value>(json, to);
}

Enum::Open Parse(
    USERVER_NAMESPACE::formats::yaml::Value json,
    USERVER_NAMESPACE::formats::parse::To<Enum::Open> to)
{
    return Parse<USERVER_NAMESPACE::formats::yaml::Value>(json, to);
}

Enum Parse(
    USERVER_NAMESPACE::formats::yaml::Value json,
    USERVER_NAMESPACE::formats::parse::To<Enum> to)
{
    return Parse<USERVER_NAMESPACE::formats::yaml::Value>(json, to);
}

Enum::Foo Parse(
    USERVER_NAMESPACE::yaml_config::Value json,
    USERVER_NAMESPACE::formats::parse::To<Enum::Foo> to)
{
    return Parse<USERVER_NAMESPACE::yaml_config::Value>(json, to);
}

Enum::Fallback Parse(
    USERVER_NAMESPACE::yaml_config::Value json,
    USERVER_NAMESPACE::formats::parse::To<Enum::Fallback> to)
{
    return Parse<USERVER_NAMESPACE::yaml_config::Value>(json, to);
}

Enum::Open Parse(
    USERVER_NAMESPACE::yaml_config::Value json,
    USERVER_NAMESPACE::formats::parse::To<Enum::Open> to)
{
    return Parse<USERVER_NAMESPACE::yaml_config::Value>(json, to);
}

Enum Parse(
    USERVER_NAMESPACE::yaml_config::Value json,
    USERVER_NAMESPACE::formats::parse::To<Enum> to)
{
    return Parse<USERVER_NAMESPACE::yaml_config::Value>(json, to);
}

Enum::Foo Convert(
      std::string_view value,
      USERVER_NAMESPACE::chaotic::convert::To<Enum::Foo>)
{
    const auto result = kFooInEnumMapping.TryFindBySecond(value);
    if (result.has_value()) {
        return *result;
    }
    throw std::runtime_error(fmt::format("Invalid enum value ({}), expected one of: {}", value, kFooInEnumMapping.DescribeSecond()));
}

std::optional<Enum::Foo> TryConvert(
    std::string_view value,
    USERVER_NAMESPACE::chaotic::convert::To<Enum::Foo>) noexcept
{
    return kFooInEnumMapping.TryFindBySecond(value);
}

Enum::Foo Parse(std::string_view value, USERVER_NAMESPACE::formats::parse::To<Enum::Foo>)
{
    return Convert(value, USERVER_NAMESPACE::chaotic::convert::To<Enum::Foo>{});
}

Enum::Fallback Convert(
      std::string_view value,
      USERVER_NAMESPACE::chaotic::convert::To<Enum::Fallback>)
{
    const auto result = kFallbackInEnumMapping.TryFindBySecond(value);
    if (result.has_value()) {
        return *result;
    }
    return Enum::Fallback::kUnknown;
}

std::optional<Enum::Fallback> TryConvert(
    std::string_view value,
    USERVER_NAMESPACE::chaotic::convert::To<Enum::Fallback>) noexcept
{
    return kFallbackInEnumMapping.TryFindBySecond(value);
}

Enum::Fallback Parse(std::string_view value, USERVER_NAMESPACE::formats::parse::To<Enum::Fallback>)
{
    return Convert(value, USERVER_NAMESPACE::chaotic::convert::To<Enum::Fallback>{});
}

Enum::Open Convert(
      std::string_view value,
      USERVER_NAMESPACE::chaotic::convert::To<Enum::Open>)
{
    const auto result = kOpenInEnumMapping.TryFindBySecond(value);
    if (result.has_value()) {
        return *result;
    }
    throw std::runtime_error(fmt::format("Invalid enum value ({}), expected one of: {}", value, kOpenInEnumMapping.DescribeSecond()));
}

std::optional<Enum::Open> TryConvert(
    std::string_view value,
    USERVER_NAMESPACE::chaotic::convert::To<Enum::Open>) noexcept
{
    return kOpenInEnumMapping.TryFindBySecond(value);
}

Enum::Open Parse(std::string_view value, USERVER_NAMESPACE::formats::parse::To<Enum::Open>)
{
    return Convert(value, USERVER_NAMESPACE::chaotic::convert::To<Enum::Open>{});
}

USERVER_NAMESPACE::formats::json::Value Serialize(
    const Enum::Foo& value,
    USERVER_NAMESPACE::formats::serialize::To<USERVER_NAMESPACE::formats::json::Value>)
{
    return USERVER_NAMESPACE::formats::json::ValueBuilder(ToStringView(value)).ExtractValue();
}

USERVER_NAMESPACE::formats::json::Value Serialize(
    const Enum::Fallback& value,
    USERVER_NAMESPACE::formats::serialize::To<USERVER_NAMESPACE::formats::json::Value>)
{
    return USERVER_NAMESPACE::formats::json::ValueBuilder(ToStringView(value)).ExtractValue();
}

USERVER_NAMESPACE::formats::json::Value Serialize(
    const Enum::Open& value,
    USERVER_NAMESPACE::formats::serialize::To<USERVER_NAMESPACE::formats::json::Value>)
{
    return USERVER_NAMESPACE::formats::json::ValueBuilder(ToStringView(value)).ExtractValue();
}

USERVER_NAMESPACE::formats::json::Value Serialize(
    [[maybe_unused]] const Enum& value,
    USERVER_NAMESPACE::formats::serialize::To<USERVER_NAMESPACE::formats::json::Value>)
{
    USERVER_NAMESPACE::formats::json::ValueBuilder vb
            = USERVER_NAMESPACE::formats::common::Type::kObject;
    if (value.foo) {
        vb["foo"] = USERVER_NAMESPACE::chaotic::Primitive<::ns::Enum::Foo>{ *value.foo };
    }
    if (value.fallback) {
        vb["fallback"] = USERVER_NAMESPACE::chaotic::Primitive<::ns::Enum::Fallback>{ *value.fallback };
    }
    if (value.open) {
        vb["open"] = USERVER_NAMESPACE::chaotic::Primitive<USERVER_NAMESPACE::utils::OpenEnum<::ns::Enum::Open>>{ *value.open };
    }

    return vb.ExtractValue();
}
void WriteToStream(
    [[maybe_unused]] const Enum::Foo& value,
    USERVER_NAMESPACE::formats::json::StringBuilder& sw)
{
        const auto result = kFooInEnumMapping.TryFindByFirst(value);
        if (result.has_value()) {
            WriteToStream(*result, sw);
        } else {
            throw std::runtime_error("Bad enum value");
        }
}

void WriteToStream(
    [[maybe_unused]] const Enum::Fallback& value,
    USERVER_NAMESPACE::formats::json::StringBuilder& sw)
{
        const auto result = kFallbackInEnumMapping.TryFindByFirst(value);
        if (result.has_value()) {
            WriteToStream(*result, sw);
        } else {
            throw std::runtime_error("Bad enum value");
        }
}

void WriteToStream(
    [[maybe_unused]] const Enum::Open& value,
    USERVER_NAMESPACE::formats::json::StringBuilder& sw)
{
        const auto result = kOpenInEnumMapping.TryFindByFirst(value);
        if (result.has_value()) {
            WriteToStream(*result, sw);
        } else {
            throw std::runtime_error("Bad enum value");
        }
}

void WriteToStream(
    [[maybe_unused]] const Enum& value,
    USERVER_NAMESPACE::formats::json::StringBuilder& sw,
    [[maybe_unused]] bool hide_brackets,
    [[maybe_unused]] std::string_view hide_field_name)
{
    std::optional<USERVER_NAMESPACE::formats::json::StringBuilder::ObjectGuard> guard;
    if (!hide_brackets) {
        guard.emplace(sw);
    }

    if (value.foo && hide_field_name != "foo") {
        sw.Key("foo");
        WriteToStream(USERVER_NAMESPACE::chaotic::Primitive<::ns::Enum::Foo>{
            *value.foo
        }, sw);
    }
    if (value.fallback && hide_field_name != "fallback") {
        sw.Key("fallback");
        WriteToStream(USERVER_NAMESPACE::chaotic::Primitive<::ns::Enum::Fallback>{
            *value.fallback
        }, sw);
    }
    if (value.open && hide_field_name != "open") {
        sw.Key("open");
        WriteToStream(USERVER_NAMESPACE::chaotic::Primitive<USERVER_NAMESPACE::utils::OpenEnum<::ns::Enum::Open>>{
            *value.open
        }, sw);
    }
}

USERVER_NAMESPACE::utils::StringLiteral ToStringView(Enum::Foo value) {
    const auto result = kFooInEnumMapping.TryFindByFirst(value);
    if (result.has_value()) {
        return *result;
    }
    throw std::runtime_error(fmt::format("Invalid enum value: {}", static_cast<int>(value)));
}

std::string ToString(Enum::Foo value) {
    return std::string{ToStringView(value)};
}

USERVER_NAMESPACE::utils::StringLiteral ToStringView(Enum::Fallback value) {
    const auto result = kFallbackInEnumMapping.TryFindByFirst(value);
    if (result.has_value()) {
        return *result;
    }
    throw std::runtime_error(fmt::format("Invalid enum value: {}", static_cast<int>(value)));
}

std::string ToString(Enum::Fallback value) {
    return std::string{ToStringView(value)};
}

USERVER_NAMESPACE::utils::StringLiteral ToStringView(Enum::Open value) {
    const auto result = kOpenInEnumMapping.TryFindByFirst(value);
    if (result.has_value()) {
        return *result;
    }
    throw std::runtime_error(fmt::format("Invalid enum value: {}", static_cast<int>(value)));
}

std::string ToString(Enum::Open value) {
    return std::string{ToStringView(value)};
}

}  // namespace ns

fmt::format_context::iterator fmt::formatter<ns::Enum::Foo>::format(const ns::Enum::Foo& value, fmt::format_context& ctx) const {
    return fmt::format_to(ctx.out(), "{}", ToStringView(value));
}

fmt::format_context::iterator fmt::formatter<ns::Enum::Fallback>::format(const ns::Enum::Fallback& value, fmt::format_context& ctx) const {
    return fmt::format_to(ctx.out(), "{}", ToStringView(value));
}

fmt::format_context::iterator fmt::formatter<ns::Enum::Open>::format(const ns::Enum::Open& value, fmt::format_context& ctx) const {
    return fmt::format_to(ctx.out(), "{}", ToStringView(value));
}

