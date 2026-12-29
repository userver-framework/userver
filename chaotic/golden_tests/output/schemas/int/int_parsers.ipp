#pragma once

#include "int.hpp"

#include <userver/chaotic/additional_properties.hpp>
#include <userver/chaotic/array.hpp>
#include <userver/chaotic/primitive.hpp>
#include <userver/chaotic/validators/max_items.hpp>
#include <userver/chaotic/validators/maximum.hpp>
#include <userver/chaotic/validators/min_items.hpp>
#include <userver/chaotic/validators/minimum.hpp>
#include <userver/chaotic/validators/unique_items.hpp>
#include <userver/chaotic/with_type.hpp>
#include <userver/formats/parse/common_containers.hpp>
#include <userver/formats/serialize/common_containers.hpp>
#include <userver/utils/trivial_map.hpp>

namespace ns {

constexpr USERVER_NAMESPACE::utils::TrivialSet k__ns__Int_PropertiesNames = [](auto selector) {
    return selector().template Type<USERVER_NAMESPACE::utils::StringLiteral>()
        .Case("foo")
        .Case("values")
        .Case("values2")
    ;
};

template <USERVER_NAMESPACE::formats::common::IsFormatValue Value>
Int Parse(
    Value value,
    USERVER_NAMESPACE::formats::parse::To<Int>)
{
    value.CheckNotMissing();
    value.CheckObjectOrNull();

    Int res{
        .foo = value["foo"].template As<
            std::optional<USERVER_NAMESPACE::chaotic::Primitive<int>>
        >(),
        .values = USERVER_NAMESPACE::chaotic::impl::ParseArrayField<
            USERVER_NAMESPACE::chaotic::Array<USERVER_NAMESPACE::chaotic::Primitive<int>, std::vector<int>>
        >(value["values"], &::ns::Int::GetFieldDefaultvalues),
        .values2 = USERVER_NAMESPACE::chaotic::impl::ParseArrayField<
            USERVER_NAMESPACE::chaotic::Array<USERVER_NAMESPACE::chaotic::Primitive<int, USERVER_NAMESPACE::chaotic::Minimum<::ns::Int::kValues2AMinimum>, USERVER_NAMESPACE::chaotic::Maximum<::ns::Int::kValues2AMaximum>>, std::vector<int>, USERVER_NAMESPACE::chaotic::MinItems<1>, USERVER_NAMESPACE::chaotic::MaxItems<3>, USERVER_NAMESPACE::chaotic::UniqueItems>
        >(value["values2"], &::ns::Int::GetFieldDefaultvalues2),
    };

    USERVER_NAMESPACE::chaotic::ValidateNoAdditionalProperties(
        value, k__ns__Int_PropertiesNames
    );

    return res;
}

}  // namespace ns

