#pragma once

USERVER_NAMESPACE_BEGIN

namespace chaotic {

/// A free-form object is a JSON value, which must still be an object
struct IsObject final {
    template <typename T, typename ErrorReporter>
    static void Validate(const T& value, ErrorReporter report_error) {
        if (!value.IsObject()) {
            report_error("Invalid value, expected an object");
        }
    }
};

}  // namespace chaotic

USERVER_NAMESPACE_END
