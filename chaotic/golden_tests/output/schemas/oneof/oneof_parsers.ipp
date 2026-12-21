#pragma once

#include "oneof.hpp"

#include <userver/chaotic/additional_properties.hpp>
#include <userver/chaotic/primitive.hpp>
#include <userver/chaotic/validators.hpp>
#include <userver/chaotic/variant.hpp>
#include <userver/chaotic/with_type.hpp>
#include <userver/formats/parse/common_containers.hpp>
#include <userver/formats/serialize/common_containers.hpp>
#include <userver/utils/trivial_map.hpp>

namespace ns {

constexpr USERVER_NAMESPACE::utils::TrivialSet k__ns__OneOf_PropertiesNames = [](auto selector) {
    return selector().template Type<USERVER_NAMESPACE::utils::StringLiteral>()
        .Case("foo")
    ;
};

template <USERVER_NAMESPACE::formats::common::IsFormatValue Value>
OneOf Parse(
    Value value,
    USERVER_NAMESPACE::formats::parse::To<OneOf>)
{
    value.CheckNotMissing();
    value.CheckObjectOrNull();

    OneOf res{
        .foo = value["foo"].template As<
            std::optional<USERVER_NAMESPACE::chaotic::Variant<USERVER_NAMESPACE::chaotic::Primitive<int>,USERVER_NAMESPACE::chaotic::Primitive<std::string>>>
        >(),
    };

    USERVER_NAMESPACE::chaotic::ValidateNoAdditionalProperties(
        value, k__ns__OneOf_PropertiesNames
    );

    return res;
}

}  // namespace ns

