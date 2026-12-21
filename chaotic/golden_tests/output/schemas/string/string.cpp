#include "string.hpp"

#include <userver/chaotic/type_bundle_cpp.hpp>

#include "string_parsers.ipp"

#include "string_sax_parsers.hpp"

namespace ns {

bool MayParseAs(
    const USERVER_NAMESPACE::formats::json::Value& value,
    USERVER_NAMESPACE::formats::parse::To<String>)
{
    if (!value.IsObject() && !value.IsNull()) {
        return false;
    }
    for (auto it = value.begin(), end = value.end(); it != end; ++it) {
        if (!k__ns__String_PropertiesNames.Contains(it.GetName())) {
            return false;
        }
    }
    return true;
}

String FromJsonString(
    std::string_view json,
    USERVER_NAMESPACE::formats::parse::To<String>)
{
    return USERVER_NAMESPACE::formats::json::parser::ParseToType<
        String,
        USERVER_NAMESPACE::chaotic::sax::impl::RemoveUserTypeParser<
            USERVER_NAMESPACE::chaotic::sax::Parser<String>
        >
    >(json);
}

std::string ToJsonString(const String& value) {
    USERVER_NAMESPACE::formats::json::StringBuilder builder;
    WriteToStream(value, builder);
    return builder.GetString();
}

bool operator==(const String & lhs,const String & rhs) {
    return true
        && lhs.foo == rhs.foo
        && lhs.with_default == rhs.with_default
        && lhs.duration_with_default == rhs.duration_with_default
    ;
}

USERVER_NAMESPACE::logging::LogHelper& operator<<(
    USERVER_NAMESPACE::logging::LogHelper& lh,
    const String& value)
{
    return lh << ToString(USERVER_NAMESPACE::formats::json::ValueBuilder(value).ExtractValue());
}

String Parse(
    USERVER_NAMESPACE::formats::json::Value json,
    USERVER_NAMESPACE::formats::parse::To<String> to)
{
    return Parse<USERVER_NAMESPACE::formats::json::Value>(json, to);
}

String Parse(
    USERVER_NAMESPACE::formats::yaml::Value json,
    USERVER_NAMESPACE::formats::parse::To<String> to)
{
    return Parse<USERVER_NAMESPACE::formats::yaml::Value>(json, to);
}

String Parse(
    USERVER_NAMESPACE::yaml_config::Value json,
    USERVER_NAMESPACE::formats::parse::To<String> to)
{
    return Parse<USERVER_NAMESPACE::yaml_config::Value>(json, to);
}

USERVER_NAMESPACE::formats::json::Value Serialize(
    [[maybe_unused]] const String& value,
    USERVER_NAMESPACE::formats::serialize::To<USERVER_NAMESPACE::formats::json::Value>)
{
    USERVER_NAMESPACE::formats::json::ValueBuilder vb
            = USERVER_NAMESPACE::formats::common::Type::kObject;
    if (value.foo) {
        vb.EmplaceNocheck("foo", *value.foo);
    }
    vb.EmplaceNocheck("with-default", value.with_default);
    vb["duration-with-default"] = USERVER_NAMESPACE::chaotic::WithType<USERVER_NAMESPACE::chaotic::Primitive<std::string>, std::chrono::milliseconds>{ value.duration_with_default };

    return vb.ExtractValue();
}

void WriteToStream(
    [[maybe_unused]] const String& value,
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
        WriteToStream(USERVER_NAMESPACE::chaotic::Primitive<std::string>{
            *value.foo
        }, sw);
    }
    if (hide_field_name != "with-default") {
        sw.Key("with-default");
        WriteToStream(USERVER_NAMESPACE::chaotic::Primitive<std::string>{
            value.with_default
        }, sw);
    }
    if (hide_field_name != "duration-with-default") {
        sw.Key("duration-with-default");
        WriteToStream(USERVER_NAMESPACE::chaotic::WithType<USERVER_NAMESPACE::chaotic::Primitive<std::string>, std::chrono::milliseconds>{
            value.duration_with_default
        }, sw);
    }
}

}  // namespace ns

