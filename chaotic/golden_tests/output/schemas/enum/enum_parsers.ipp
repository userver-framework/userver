#pragma once

#include "enum.hpp"

#include <userver/chaotic/additional_properties.hpp>
#include <userver/chaotic/exception.hpp>
#include <userver/chaotic/primitive.hpp>
#include <userver/chaotic/with_type.hpp>
#include <userver/formats/common/meta.hpp>
#include <userver/formats/parse/common_containers.hpp>
#include <userver/formats/serialize/common_containers.hpp>
#include <userver/utils/trivial_map.hpp>

namespace ns {

constexpr USERVER_NAMESPACE::utils::TrivialBiMap kFooInEnumMapping = [](auto selector) {
    return selector().template Type<Enum::Foo, USERVER_NAMESPACE::utils::StringLiteral>()
        .Case(Enum::Foo::kOne, "one")
        .Case(Enum::Foo::kTwo, "two")
        .Case(Enum::Foo::kThree, "three")
    ;
};

constexpr USERVER_NAMESPACE::utils::TrivialBiMap kFallbackInEnumMapping = [](auto selector) {
    return selector().template Type<Enum::Fallback, USERVER_NAMESPACE::utils::StringLiteral>()
        .Case(Enum::Fallback::kUnknown, "unknown")
        .Case(Enum::Fallback::kOne, "one")
        .Case(Enum::Fallback::kTwo, "two")
    ;
};

constexpr USERVER_NAMESPACE::utils::TrivialBiMap kOpenInEnumMapping = [](auto selector) {
    return selector().template Type<Enum::Open, USERVER_NAMESPACE::utils::StringLiteral>()
        .Case(Enum::Open::kOrder, "order")
        .Case(Enum::Open::kShipment, "shipment")
    ;
};

constexpr USERVER_NAMESPACE::utils::TrivialSet k__ns__Enum_PropertiesNames = [](auto selector) {
    return selector().template Type<USERVER_NAMESPACE::utils::StringLiteral>()
        .Case("foo")
        .Case("fallback")
        .Case("open")
    ;
};

template <USERVER_NAMESPACE::formats::common::IsFormatValue Value>
Enum::Foo Parse(
    Value val,
    USERVER_NAMESPACE::formats::parse::To<Enum::Foo>)
{
    const auto value = val.template As<std::string>();
    const auto result = kFooInEnumMapping.TryFindBySecond(value);
    if (result.has_value()) {
        return *result;
    }
    USERVER_NAMESPACE::chaotic::ThrowForValue(fmt::format("Invalid enum value ({}), expected one of: {}", value, kFooInEnumMapping.DescribeSecond()), val);
}

template <USERVER_NAMESPACE::formats::common::IsFormatValue Value>
Enum::Fallback Parse(
    Value val,
    USERVER_NAMESPACE::formats::parse::To<Enum::Fallback>)
{
    const auto value = val.template As<std::string>();
    const auto result = kFallbackInEnumMapping.TryFindBySecond(value);
    if (result.has_value()) {
        return *result;
    }
    return Enum::Fallback::kUnknown;
}

template <USERVER_NAMESPACE::formats::common::IsFormatValue Value>
Enum::Open Parse(
    Value val,
    USERVER_NAMESPACE::formats::parse::To<Enum::Open>)
{
    const auto value = val.template As<std::string>();
    const auto result = kOpenInEnumMapping.TryFindBySecond(value);
    if (result.has_value()) {
        return *result;
    }
    USERVER_NAMESPACE::chaotic::ThrowForValue(fmt::format("Invalid enum value ({}), expected one of: {}", value, kOpenInEnumMapping.DescribeSecond()), val);
}

template <USERVER_NAMESPACE::formats::common::IsFormatValue Value>
Enum Parse(
    Value value,
    USERVER_NAMESPACE::formats::parse::To<Enum>)
{
    value.CheckNotMissing();
    value.CheckObjectOrNull();

    Enum res{
        .foo = value["foo"].template As<
            std::optional<USERVER_NAMESPACE::chaotic::Primitive<::ns::Enum::Foo>>
        >(),
        .fallback = value["fallback"].template As<
            std::optional<USERVER_NAMESPACE::chaotic::Primitive<::ns::Enum::Fallback>>
        >(),
        .open = value["open"].template As<
            std::optional<USERVER_NAMESPACE::chaotic::Primitive<USERVER_NAMESPACE::utils::OpenEnum<::ns::Enum::Open>>>
        >(),
    };

    USERVER_NAMESPACE::chaotic::ValidateNoAdditionalProperties(
        value, k__ns__Enum_PropertiesNames
    );

    return res;
}

}  // namespace ns

