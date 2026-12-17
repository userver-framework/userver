#pragma once

#include <optional>
#include <string>
#include <utility>
#include <variant>

#include <userver/formats/json/string_builder.hpp>
#include <userver/formats/json/value.hpp>
#include <userver/formats/parse/to.hpp>
#include <userver/formats/serialize/to.hpp>
#include <userver/utils/constexpr_indices.hpp>
#include <userver/utils/overloaded.hpp>
#include <userver/utils/trivial_map.hpp>

USERVER_NAMESPACE_BEGIN

namespace chaotic {

template <typename BuilderFunc>
struct OneOfStringSettings {
    using KeyType = std::string;

    utils::StringLiteral property_name;
    [[no_unique_address]] utils::TrivialSet<BuilderFunc> mapping;

    static std::string_view FieldToString(const KeyType& key) { return key; }
};

template <typename BuilderFunc>
OneOfStringSettings(const char*, utils::TrivialSet<BuilderFunc>) -> OneOfStringSettings<BuilderFunc>;

template <typename BuilderFunc>
struct OneOfIntegerSettings {
    using KeyType = int64_t;

    utils::StringLiteral property_name;
    [[no_unique_address]] utils::TrivialSet<BuilderFunc> mapping;

    static std::string FieldToString(KeyType key) { return std::to_string(key); }
};

template <typename BuilderFunc>
OneOfIntegerSettings(const char*, utils::TrivialSet<BuilderFunc>) -> OneOfIntegerSettings<BuilderFunc>;

template <const auto* Settings, typename... T>
struct OneOfWithDiscriminator {
    const std::variant<formats::common::ParseType<formats::json::Value, T>...>& value;
};

template <const auto* Settings, typename... T, typename Value>
std::variant<formats::common::ParseType<Value, T>...>
Parse(Value value, formats::parse::To<OneOfWithDiscriminator<Settings, T...>>) {
    using SettingsType = std::decay_t<decltype(*Settings)>;
    const auto field = value[Settings->property_name].template As<typename SettingsType::KeyType>();

    const auto index = Settings->mapping.GetIndex(field);
    if (!index.has_value()) {
        throw formats::json::UnknownDiscriminatorException(value.GetPath(), SettingsType::FieldToString(field));
    }

    using Result = std::variant<formats::common::ParseType<formats::json::Value, T>...>;

    std::optional<Result> result;
    utils::WithConstexprIndex<sizeof...(T)>(index.value(), [&](auto index_constant) {
        constexpr auto kIndex = decltype(index_constant)::value;
        result.emplace(std::in_place_index<kIndex>, value.template As<std::variant_alternative_t<kIndex, Result>>());
    });
    return std::move(result).value();
}

template <const auto* Settings, typename... T, typename Value>
Value Serialize(const OneOfWithDiscriminator<Settings, T...>& var, formats::serialize::To<Value>) {
    auto result = std::visit(
        USERVER_NAMESPACE::utils::Overloaded{[](const formats::common::ParseType<Value, T>& item) {
            return typename Value::Builder(T{item});
        }...},
        var.value
    );

    // overwriting
    result[std::string{Settings->property_name}] = Settings->mapping.GetKeyByIndex(var.value.index());

    return result.ExtractValue();
}

template <const auto* Settings, typename... T>
void WriteToStream(
    const OneOfWithDiscriminator<Settings, T...>& var,
    formats::json::StringBuilder& sw,
    bool hide_brackets = false,
    std::string_view hide_field_name = {}
) {
    std::optional<formats::json::StringBuilder::ObjectGuard> guard;
    if (!hide_brackets) {
        guard.emplace(sw);
    }
    UASSERT(hide_field_name.empty());

    sw.Key(Settings->property_name);
    WriteToStream(Settings->mapping.GetKeyByIndex(var.value.index()), sw);

    std::visit(
        utils::Overloaded{[&sw](const formats::common::ParseType<formats::json::Value, T>& item) {
            WriteToStream(T{item}, sw, true, Settings->property_name);
        }...},
        var.value
    );
}

}  // namespace chaotic

USERVER_NAMESPACE_END
