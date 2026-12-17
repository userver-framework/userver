#include "int.hpp"

#include <userver/chaotic/type_bundle_cpp.hpp>

#include "int_parsers.ipp"

#include "int_sax_parsers.hpp"

namespace ns {

bool MayParseAs(
    const USERVER_NAMESPACE::formats::json::Value& value,
    USERVER_NAMESPACE::formats::parse::To<Int>)
{
    if (!value.IsObject() && !value.IsNull()) {
        return false;
    }
    for (auto it = value.begin(), end = value.end(); it != end; ++it) {
        if (!k__ns__Int_PropertiesNames.Contains(it.GetName())) {
            return false;
        }
    }
    return true;
}

Int FromJsonString(
    std::string_view json,
    USERVER_NAMESPACE::formats::parse::To<Int>)
{
    return USERVER_NAMESPACE::formats::json::parser::ParseToType<
        Int,
        USERVER_NAMESPACE::chaotic::sax::impl::RemoveUserTypeParser<
            USERVER_NAMESPACE::chaotic::sax::Parser<Int>
        >
    >(json);
}

std::string ToJsonString(const Int& value) {
    USERVER_NAMESPACE::formats::json::StringBuilder builder;
    WriteToStream(value, builder);
    return builder.GetString();
}

bool operator==(const Int & lhs,const Int & rhs) {
    return true
        && lhs.foo == rhs.foo
        && lhs.values == rhs.values
        && lhs.values2 == rhs.values2
    ;
}

USERVER_NAMESPACE::logging::LogHelper& operator<<(
    USERVER_NAMESPACE::logging::LogHelper& lh,
    const Int& value)
{
    return lh << ToString(USERVER_NAMESPACE::formats::json::ValueBuilder(value).ExtractValue());
}

Int Parse(
    USERVER_NAMESPACE::formats::json::Value json,
    USERVER_NAMESPACE::formats::parse::To<Int> to)
{
    return Parse<USERVER_NAMESPACE::formats::json::Value>(json, to);
}

Int Parse(
    USERVER_NAMESPACE::formats::yaml::Value json,
    USERVER_NAMESPACE::formats::parse::To<Int> to)
{
    return Parse<USERVER_NAMESPACE::formats::yaml::Value>(json, to);
}

Int Parse(
    USERVER_NAMESPACE::yaml_config::Value json,
    USERVER_NAMESPACE::formats::parse::To<Int> to)
{
    return Parse<USERVER_NAMESPACE::yaml_config::Value>(json, to);
}

std::vector<int> Int::GetFieldDefaultvalues() {
    return std::vector<int>{1, 2};
}
std::vector<int> Int::GetFieldDefaultvalues2() {
    return std::vector<int>{3, 4};
}

USERVER_NAMESPACE::formats::json::Value Serialize(
    [[maybe_unused]] const Int& value,
    USERVER_NAMESPACE::formats::serialize::To<USERVER_NAMESPACE::formats::json::Value>)
{
    USERVER_NAMESPACE::formats::json::ValueBuilder vb
            = USERVER_NAMESPACE::formats::common::Type::kObject;
    if (value.foo) {
        vb.EmplaceNocheck("foo", *value.foo);
    }
    vb["values"] = USERVER_NAMESPACE::chaotic::Array<USERVER_NAMESPACE::chaotic::Primitive<int>, std::vector<int>>{ value.values };
    vb["values2"] = USERVER_NAMESPACE::chaotic::Array<USERVER_NAMESPACE::chaotic::Primitive<int, USERVER_NAMESPACE::chaotic::Minimum<::ns::Int::kValues2AMinimum>, USERVER_NAMESPACE::chaotic::Maximum<::ns::Int::kValues2AMaximum>>, std::vector<int>, USERVER_NAMESPACE::chaotic::MinItems<1>, USERVER_NAMESPACE::chaotic::MaxItems<3>, USERVER_NAMESPACE::chaotic::UniqueItems>{ value.values2 };

    return vb.ExtractValue();
}

void WriteToStream(
    [[maybe_unused]] const Int& value,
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
        WriteToStream(USERVER_NAMESPACE::chaotic::Primitive<int>{
            *value.foo
        }, sw);
    }
    if (hide_field_name != "values") {
        sw.Key("values");
        WriteToStream(USERVER_NAMESPACE::chaotic::Array<USERVER_NAMESPACE::chaotic::Primitive<int>, std::vector<int>>{
            value.values
        }, sw);
    }
    if (hide_field_name != "values2") {
        sw.Key("values2");
        WriteToStream(USERVER_NAMESPACE::chaotic::Array<USERVER_NAMESPACE::chaotic::Primitive<int, USERVER_NAMESPACE::chaotic::Minimum<::ns::Int::kValues2AMinimum>, USERVER_NAMESPACE::chaotic::Maximum<::ns::Int::kValues2AMaximum>>, std::vector<int>, USERVER_NAMESPACE::chaotic::MinItems<1>, USERVER_NAMESPACE::chaotic::MaxItems<3>, USERVER_NAMESPACE::chaotic::UniqueItems>{
            value.values2
        }, sw);
    }
}

}  // namespace ns

