#pragma once

#include <algorithm>
#include <cstddef>
#include <exception>
#include <string_view>
#include <vector>

#include <userver/chaotic/exception.hpp>
#include <userver/chaotic/validators/validate.hpp>
#include <userver/formats/json/string_builder_fwd.hpp>
#include <userver/formats/json/value.hpp>
#include <userver/formats/parse/common_containers.hpp>
#include <userver/formats/parse/may_parse.hpp>
#include <userver/formats/parse/to.hpp>
#include <userver/utils/meta.hpp>

USERVER_NAMESPACE_BEGIN

namespace chaotic {

namespace impl {

// A custom conversion or container can change the number or identity of the resulting elements.
template <typename... Validators, typename T>
T ValidateArrayDefault(T value, std::string_view path) {
    const auto report_error = [path](std::string_view message) { throw ArrayDefaultError(message, path); };
    (Validators::Validate(value, report_error), ...);
    return value;
}

template <typename Descriptor, typename Value, typename DefaultGetter>
auto ParseArrayField(const Value& value, DefaultGetter get_default) {
    if (value.IsMissing()) {
        try {
            return get_default();
        } catch (const ArrayDefaultError& error) {
            throw chaotic::Error<Value>(error.what());
        } catch (const std::exception& error) {
            chaotic::ThrowForValue(error.what(), value);
        }
    }
    value.CheckArray();
    return value.template As<Descriptor>();
}

}  // namespace impl

template <typename ItemType, typename UserType, typename... Validators>
struct Array final {
    const UserType& value;
};

template <typename Value, typename ItemType, typename UserType, typename... Validators>
UserType Parse(const Value& value, formats::parse::To<Array<ItemType, UserType, Validators...>>) {
    value.CheckNotMissing();
    value.CheckArrayOrNull();

    UserType arr;
    if constexpr (meta::IsReservable<UserType>) {
        auto size = value.GetSize();
        if constexpr (requires { arr.max_size(); }) {
            size = std::min<std::size_t>(size, arr.max_size());
        }
        arr.reserve(size);
    }
    // Note: call arr.end() *after* reserve() as the latter may invalidate end()
    auto inserter = std::inserter(arr, arr.end());
    for (const auto& item : value) {
        *inserter = item.template As<ItemType>();
        ++inserter;
    }

    chaotic::Validate<Validators...>(arr, value);

    return arr;
}

template <typename Value, typename ItemType, typename... Validators>
std::vector<formats::common::ParseType<Value, ItemType>>
Parse(const Value& value, formats::parse::To<Array<ItemType, std::vector<formats::common::ParseType<Value, ItemType>>, Validators...>>) {
    value.CheckNotMissing();
    value.CheckArrayOrNull();

    std::vector<formats::common::ParseType<Value, ItemType>> arr;
    arr.reserve(value.GetSize());
    for (const auto& item : value) {
        arr.emplace_back(item.template As<ItemType>());
    }

    chaotic::Validate<Validators...>(arr, value);

    return arr;
}

/// @brief Returns `false` if the value is neither an array nor `null`, see @ref formats::parse::MayParseAs.
template <typename ItemType, typename UserType, typename... Validators>
bool MayParseAs(const formats::json::Value& value, formats::parse::To<Array<ItemType, UserType, Validators...>>) {
    return value.IsArray() || value.IsNull();
}

template <typename Value, typename ItemType, typename UserType, typename... Validators>
Value Serialize(const Array<ItemType, UserType, Validators...>& ps, formats::serialize::To<Value>) {
    typename Value::Builder vb{formats::common::Type::kArray};
    if constexpr (requires { vb.Reserve(ps.value.size()); }) {
        vb.Reserve(ps.value.size());
    }
    for (const auto& item : ps.value) {
        vb.PushBack(ItemType{item});
    }
    return vb.ExtractValue();
}

template <typename ItemType, typename UserType, typename... Validators, typename StringBuilder>
void WriteToStream(const Array<ItemType, UserType, Validators...>& ps, StringBuilder& sw) {
    const typename StringBuilder::ArrayGuard guard{sw};
    for (const auto& item : ps.value) {
        WriteToStream(ItemType{item}, sw);
    }
}

}  // namespace chaotic

USERVER_NAMESPACE_END
