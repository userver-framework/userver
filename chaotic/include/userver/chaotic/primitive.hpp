#pragma once

#include <string_view>

#include <userver/chaotic/convert/to.hpp>
#include <userver/chaotic/validators/validate.hpp>
#include <userver/formats/json/string_builder_fwd.hpp>
#include <userver/formats/parse/may_parse.hpp>
#include <userver/formats/parse/to.hpp>
#include <userver/formats/serialize/to.hpp>
#include <userver/utils/assert.hpp>

USERVER_NAMESPACE_BEGIN

namespace chaotic {

template <typename RawType, typename... Validators>
struct Primitive final {
    const RawType& value;
};

template <typename Value, typename RawType, typename... Validators>
RawType Parse(const Value& value, formats::parse::To<Primitive<RawType, Validators...>>) {
    auto result = value.template As<RawType>();
    chaotic::Validate<Validators...>(result, value);
    return result;
}

/// @brief Returns `false` if parsing `RawType` is certain to fail, see @ref formats::parse::MayParseAs.
template <typename Value, typename RawType, typename... Validators>
bool MayParseAs(const Value& value, formats::parse::To<Primitive<RawType, Validators...>>) {
    return formats::parse::MayParseAs<RawType>(value);
}

template <typename Value, typename RawType, typename... Validators>
Value Serialize(const Primitive<RawType, Validators...>& ps, formats::serialize::To<Value>) {
    return typename Value::Builder{ps.value}.ExtractValue();
}

template <typename RawType, typename... Validators>
void WriteToStream(
    const Primitive<RawType, Validators...>& ps,
    formats::json::StringBuilder& sw,
    bool hide_brackets = false,
    std::string_view hide_field_name = {}
) {
    if constexpr (requires { WriteToStream(ps.value, sw, hide_brackets, hide_field_name); }) {
        WriteToStream(ps.value, sw, hide_brackets, hide_field_name);
    } else {
        UASSERT(hide_brackets == false);
        UASSERT(hide_field_name.empty());
        WriteToStream(ps.value, sw);
    }
}

}  // namespace chaotic

USERVER_NAMESPACE_END
