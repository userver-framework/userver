#pragma once

#include <type_traits>

#include <fmt/format.h>

USERVER_NAMESPACE_BEGIN

namespace chaotic {

template <const auto& Value>
struct ExclusiveMinimum final {
    template <typename T, typename ErrorReporter>
    static void Validate(T value, ErrorReporter report_error) {
        static_assert(std::is_arithmetic_v<T>);

        if (value <= Value) {
            report_error(fmt::format("Invalid value, exclusive minimum={}, given={}", Value, value));
        }
    }
};

}  // namespace chaotic

USERVER_NAMESPACE_END
