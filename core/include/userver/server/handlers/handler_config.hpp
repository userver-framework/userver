#pragma once

/// @file userver/server/handlers/handler_config.hpp
/// @brief HTTP handler static configuration

#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <userver/formats/json/masking.hpp>
#include <userver/server/handlers/auth/handler_auth_config.hpp>
#include <userver/server/handlers/fallback_handlers.hpp>
#include <userver/server/http/http_status.hpp>
#include <userver/server/request/request_config.hpp>
#include <userver/utils/overloaded.hpp>

USERVER_NAMESPACE_BEGIN

namespace server {
struct ServerConfig;
}  // namespace server

namespace server::handlers {

/// Defines matching behavior for paths with trailing slashes.
enum class UrlTrailingSlashOption {
    kBoth,         ///< ignore trailing slashes when matching paths
    kStrictMatch,  ///< require exact match for trailing slashes in paths

    kDefault = kBoth,
};

struct HandlerConfig {
    /// Either a path pattern of the handler that may contain path-argument placeholders, or a fallback handler
    std::variant<std::string, FallbackHandler> path;
    std::optional<std::string> task_processor;
    std::string method;
    request::HttpRequestConfig request_config{};
    size_t request_body_size_log_limit{0};
    size_t request_headers_size_log_limit{0};
    size_t response_data_size_log_limit{0};
    std::optional<auth::HandlerAuthConfig> auth;
    UrlTrailingSlashOption url_trailing_slash{UrlTrailingSlashOption::kDefault};
    std::optional<size_t> max_requests_in_flight;
    std::optional<size_t> max_requests_per_second;
    bool decompress_request{true};
    bool throttling_enabled{true};
    bool response_body_stream{false};
    std::optional<bool> set_response_server_hostname;
    bool set_tracing_headers{true};
    bool deadline_propagation_enabled{true};
    bool deadline_propagation_prefer_timestamp{false};
    bool enable_write_statistics{true};
    http::HttpStatus deadline_expired_status_code{498};

    /// Force logging of this handler's request spans.
    bool always_log_request_span{false};

    /// Static request JSON masking policy, combined with dynamic rules by the logging helpers.
    std::optional<formats::json::MaskingRules> json_request_body_masking;

    /// Static response JSON masking policy, combined with dynamic rules by the logging helpers.
    std::optional<formats::json::MaskingRules> json_response_body_masking;

    const std::string& GetLowCardinalityRequestPath() const;
};

HandlerConfig ParseHandlerConfigsWithDefaults(
    const yaml_config::YamlConfig& value,
    const server::ServerConfig& server_config,
    bool is_monitor = false
);

}  // namespace server::handlers

USERVER_NAMESPACE_END
