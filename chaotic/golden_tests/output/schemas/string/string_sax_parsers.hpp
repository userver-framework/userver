#pragma once

#include "string.hpp"

#include <userver/chaotic/additional_properties.hpp>
#include <userver/chaotic/primitive.hpp>
#include <userver/chaotic/validators.hpp>
#include <userver/chaotic/with_type.hpp>
#include <userver/formats/parse/common_containers.hpp>
#include <userver/formats/serialize/common_containers.hpp>
#include <userver/utils/trivial_map.hpp>
#include <userver/chaotic/sax_parser.hpp>

namespace ns {

constexpr inline USERVER_NAMESPACE::utils::StringLiteral k_ns_StringFieldNamefoo = "foo";
constexpr inline USERVER_NAMESPACE::utils::StringLiteral k_ns_StringFieldNamewith_default = "with-default";
constexpr inline USERVER_NAMESPACE::utils::StringLiteral k_ns_StringFieldNameduration_with_default = "duration-with-default";

[[maybe_unused]] USERVER_NAMESPACE::chaotic::sax::Parser<USERVER_NAMESPACE::chaotic::Object<::ns::String, USERVER_NAMESPACE::chaotic::UnknownFields::Forbid, USERVER_NAMESPACE::chaotic::Field<::ns::String, USERVER_NAMESPACE::chaotic::Optional<USERVER_NAMESPACE::chaotic::Primitive<std::string>>, &::ns::String::foo, k_ns_StringFieldNamefoo>, USERVER_NAMESPACE::chaotic::Field<::ns::String, USERVER_NAMESPACE::chaotic::Defaulted<USERVER_NAMESPACE::chaotic::Primitive<std::string>, USERVER_NAMESPACE::utils::StringLiteral, ::ns::String::kFieldDefaultwith_default>, &::ns::String::with_default, k_ns_StringFieldNamewith_default>, USERVER_NAMESPACE::chaotic::Field<::ns::String, USERVER_NAMESPACE::chaotic::Defaulted<USERVER_NAMESPACE::chaotic::WithType<USERVER_NAMESPACE::chaotic::Primitive<std::string>, std::chrono::milliseconds>, USERVER_NAMESPACE::utils::StringLiteral, ::ns::String::kFieldDefaultduration_with_default>, &::ns::String::duration_with_default, k_ns_StringFieldNameduration_with_default>>>
    ParserOf(USERVER_NAMESPACE::chaotic::sax::Type<String>);

}  // namespace ns

