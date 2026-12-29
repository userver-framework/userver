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
#include <userver/chaotic/sax_parser.hpp>

namespace ns {

constexpr inline USERVER_NAMESPACE::utils::StringLiteral k_ns_IntFieldNamefoo = "foo";
constexpr inline USERVER_NAMESPACE::utils::StringLiteral k_ns_IntFieldNamevalues = "values";
constexpr inline USERVER_NAMESPACE::utils::StringLiteral k_ns_IntFieldNamevalues2 = "values2";

[[maybe_unused]] USERVER_NAMESPACE::chaotic::sax::Parser<USERVER_NAMESPACE::chaotic::Object<::ns::Int, USERVER_NAMESPACE::chaotic::UnknownFields::Forbid, USERVER_NAMESPACE::chaotic::Field<::ns::Int, USERVER_NAMESPACE::chaotic::Optional<USERVER_NAMESPACE::chaotic::Primitive<int>>, &::ns::Int::foo, k_ns_IntFieldNamefoo>, USERVER_NAMESPACE::chaotic::Field<::ns::Int, USERVER_NAMESPACE::chaotic::DefaultedLazy<USERVER_NAMESPACE::chaotic::Array<USERVER_NAMESPACE::chaotic::Primitive<int>, std::vector<int>>, ::ns::Int::GetFieldDefaultvalues>, &::ns::Int::values, k_ns_IntFieldNamevalues>, USERVER_NAMESPACE::chaotic::Field<::ns::Int, USERVER_NAMESPACE::chaotic::DefaultedLazy<USERVER_NAMESPACE::chaotic::Array<USERVER_NAMESPACE::chaotic::Primitive<int, USERVER_NAMESPACE::chaotic::Minimum<::ns::Int::kValues2AMinimum>, USERVER_NAMESPACE::chaotic::Maximum<::ns::Int::kValues2AMaximum>>, std::vector<int>, USERVER_NAMESPACE::chaotic::MinItems<1>, USERVER_NAMESPACE::chaotic::MaxItems<3>, USERVER_NAMESPACE::chaotic::UniqueItems>, ::ns::Int::GetFieldDefaultvalues2>, &::ns::Int::values2, k_ns_IntFieldNamevalues2>>>
    ParserOf(USERVER_NAMESPACE::chaotic::sax::Type<Int>);

}  // namespace ns

