#pragma once

#include <concepts>
#include <string>
#include <string_view>
#include <utility>

#include <userver/chaotic/convert.hpp>
#include <userver/formats/common/meta.hpp>
#include <userver/formats/parse/to.hpp>
#include <userver/formats/serialize/to.hpp>
#include <userver/utils/open_enum.hpp>

USERVER_NAMESPACE_BEGIN

namespace chaotic::convert {

template <typename Known>
utils::OpenEnum<Known> Convert(std::string_view value, To<utils::OpenEnum<Known>>) {
    return utils::OpenEnum<Known>{std::string{value}};
}

template <typename Known>
utils::OpenEnum<Known> Convert(std::same_as<std::string> auto&& value, To<utils::OpenEnum<Known>>) {
    return utils::OpenEnum<Known>{std::forward<decltype(value)>(value)};
}

template <typename Known>
std::string Convert(const utils::OpenEnum<Known>& value, To<std::string>) {
    return value.RawCopy();
}

}  // namespace chaotic::convert

namespace utils {

template <formats::common::IsFormatValue Value, typename Known>
OpenEnum<Known> Parse(const Value& value, formats::parse::To<OpenEnum<Known>>) {
    return OpenEnum<Known>{value.template As<std::string>()};
}

template <typename Known>
OpenEnum<Known> Parse(std::string_view value, formats::parse::To<OpenEnum<Known>>) {
    return chaotic::ConvertTo<OpenEnum<Known>>(value);
}

template <formats::common::IsFormatValue Value, typename Known>
bool MayParseAs(const Value& value, formats::parse::To<OpenEnum<Known>>) {
    return value.IsString();
}

template <typename Value, typename Known>
Value Serialize(const OpenEnum<Known>& value, formats::serialize::To<Value>) {
    return typename Value::Builder{value.RawView()}.ExtractValue();
}

template <typename StringBuilder, typename Known>
void WriteToStream(const OpenEnum<Known>& value, StringBuilder& sw) {
    WriteToStream(value.RawView(), sw);
}

}  // namespace utils

USERVER_NAMESPACE_END
