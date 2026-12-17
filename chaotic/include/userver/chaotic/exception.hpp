#pragma once

#include <stdexcept>
#include <string_view>

#include <fmt/format.h>

USERVER_NAMESPACE_BEGIN

namespace chaotic {

template <typename Value>
class Error final : public Value::ParseException {
    using Value::ParseException::ParseException;
};

template <typename Value>
[[noreturn]] inline void ThrowForValue(std::string_view str, const Value& value) {
    throw Error<Value>(fmt::format("Error at path '{}': {}", value.GetPath(), str));
}

template <typename Value>
[[noreturn]] inline void ThrowForPath(std::string_view str, std::string_view path) {
    throw Error<Value>(fmt::format("Error at path '{}': {}", path, str));
}

namespace impl {

// Defaults may also be constructed outside a parser, when there is no input format.
class ArrayDefaultError final : public std::runtime_error {
public:
    ArrayDefaultError(std::string_view message, std::string_view schema_path)
        : std::runtime_error(fmt::format("Error at path '{}': {}", schema_path, message))
    {}
};

}  // namespace impl

}  // namespace chaotic

USERVER_NAMESPACE_END
