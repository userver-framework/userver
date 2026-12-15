#pragma once

#include <cstdint>
#include <initializer_list>

#include <userver/http/status_code.hpp>

USERVER_NAMESPACE_BEGIN

namespace clients::http {

/// @brief Owning allocation-free set of explicitly expected HTTP status codes.
/// Only named @ref http::StatusCode values of 400 and above are supported.
class ExpectedStatusCodes final {
public:
    constexpr ExpectedStatusCodes() = default;
    /// @throws std::invalid_argument if a status code is not a named HTTP error status.
    ExpectedStatusCodes(std::initializer_list<USERVER_NAMESPACE::http::StatusCode> status_codes);

    constexpr ExpectedStatusCodes(const ExpectedStatusCodes&) = default;
    constexpr ExpectedStatusCodes& operator=(const ExpectedStatusCodes&) = default;

    bool Contains(USERVER_NAMESPACE::http::StatusCode status_code) const;
    /// @brief Add or remove a status code from the set.
    /// @throws std::invalid_argument if a status code is not a named HTTP error status; the set is unchanged.
    void Set(USERVER_NAMESPACE::http::StatusCode status_code, bool expected);
    bool operator==(const ExpectedStatusCodes&) const = default;

private:
    std::uint64_t status_codes_{};
};

}  // namespace clients::http

USERVER_NAMESPACE_END
