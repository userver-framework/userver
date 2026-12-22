#pragma once

#include <cstdint>

#include <fmt/format.h>

USERVER_NAMESPACE_BEGIN

namespace chaotic {

template <std::int64_t Value>
struct MinItems final {
    template <typename T, typename ErrorReporter>
    static void Validate(const T& value, ErrorReporter report_error) {
        if (value.size() < Value) {
            report_error(fmt::format("Too short array, minimum length={}, given={}", Value, value.size()));
        }
    }
};

}  // namespace chaotic

USERVER_NAMESPACE_END
