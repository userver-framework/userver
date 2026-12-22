#pragma once

#include <string_view>

#include <userver/chaotic/exception.hpp>

USERVER_NAMESPACE_BEGIN

namespace chaotic {

template <typename... Validators, typename Obj, typename Value>
void Validate(const Obj& obj, const Value& value) {
    [[maybe_unused]] const auto error_reporter = [&value](std::string_view error) {
        chaotic::ThrowForValue(error, value);
    };
    (Validators::Validate(obj, error_reporter), ...);
}

}  // namespace chaotic

USERVER_NAMESPACE_END
