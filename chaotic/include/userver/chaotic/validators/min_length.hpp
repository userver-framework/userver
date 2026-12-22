#pragma once

#include <cstdint>
#include <string_view>

#include <userver/utils/text_light.hpp>

#include <fmt/format.h>

USERVER_NAMESPACE_BEGIN

namespace chaotic {

template <std::int64_t Value>
struct MinLength final {
    template <typename ErrorReporter>
    static void Validate(std::string_view value, ErrorReporter report_error) {
        const auto length = utils::text::utf8::GetCodePointsCount(value);
        if (length < Value) {
            report_error(fmt::format("Too short string, minimum length={}, given={}", Value, length));
        }
    }
};

}  // namespace chaotic

USERVER_NAMESPACE_END
