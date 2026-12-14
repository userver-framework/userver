#pragma once

/// @file userver/server/handlers/json_body_logging.hpp
/// @brief JSON body logging helpers for generated HTTP handlers.

#include <optional>
#include <string>
#include <string_view>

#include <userver/dynamic_config/fwd.hpp>

USERVER_NAMESPACE_BEGIN

namespace server::handlers {

struct HandlerConfig;

/// @brief Options for JSON body logging.
struct JsonBodyLoggingOptions final {
    /// Optional handler lookup key override for @ref USERVER_HTTP_SERVER_LOGS.
    /// When unset, uses the low-cardinality path from @ref server::handlers::HandlerConfig.
    std::optional<std::string_view> handler_name_override;
};

/// @brief Apply the request JSON masking policy and limit to a logging hook's output.
///
/// Applies the handler's static policy and the policy from @p snapshot after custom logging hooks.
/// Uses the configured handler path or @ref server::handlers::JsonBodyLoggingOptions::handler_name_override.
/// With no matching policy, returns the body unchanged.
///
/// A limit or parse error returns the masked UTF-8 prefix with a diagnostic suffix giving the input size in bytes.
/// The prefix and suffix together fit the limit. If the suffix alone exceeds the limit, it is truncated.
/// With masking enabled, a zero limit returns an empty string.
std::string MaskJsonRequestBodyForLogging(
    const std::string& body,
    const dynamic_config::Snapshot& snapshot,
    const HandlerConfig& config,
    JsonBodyLoggingOptions options = {}
);

/// @overload
/// Reuses the input string when no masking policy is configured.
std::string MaskJsonRequestBodyForLogging(
    std::string&& body,
    const dynamic_config::Snapshot& snapshot,
    const HandlerConfig& config,
    JsonBodyLoggingOptions options = {}
);

/// @brief Apply the response JSON masking policy and limit.
///
/// Explicit policies apply to typed and non-schema response bodies alike.
/// @copydetails server::handlers::MaskJsonRequestBodyForLogging
std::string MaskJsonResponseBodyForLogging(
    const std::string& body,
    const dynamic_config::Snapshot& snapshot,
    const HandlerConfig& config,
    JsonBodyLoggingOptions options = {}
);

/// @overload
/// Reuses the input string when no masking policy is configured.
std::string MaskJsonResponseBodyForLogging(
    std::string&& body,
    const dynamic_config::Snapshot& snapshot,
    const HandlerConfig& config,
    JsonBodyLoggingOptions options = {}
);

}  // namespace server::handlers

USERVER_NAMESPACE_END
