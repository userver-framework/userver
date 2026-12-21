#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <string_view>

#include <userver/utils/zstring_view.hpp>

USERVER_NAMESPACE_BEGIN

namespace clients::http {

enum class HttpMethod;

namespace impl {

/// @brief Access to an alternative HTTP request during middleware hooks.
/// @ref clients::http::MiddlewareRequest borrows the backend for the duration of a hook.
class MiddlewareRequestBackend {
public:
    virtual ~MiddlewareRequestBackend();

    virtual void SetHeader(std::string_view name, std::string_view value) = 0;

    virtual void AddQueryParams(std::string_view params) = 0;

    virtual void SetTimeout(std::chrono::milliseconds ms) = 0;

    virtual void SetProxy(utils::zstring_view value) = 0;

    virtual bool IsProxySet() const = 0;

    virtual const std::string& GetOriginalUrl() const = 0;

    virtual HttpMethod GetMethod() const noexcept = 0;

    virtual std::optional<std::string_view> GetUrlTemplate() const noexcept = 0;
};

}  // namespace impl

}  // namespace clients::http

USERVER_NAMESPACE_END
