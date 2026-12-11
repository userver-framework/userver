#include "http_server_logs.hpp"

#include <algorithm>
#include <exception>
#include <optional>
#include <utility>

#include <fmt/compile.h>
#include <fmt/format.h>

#include <userver/server/handlers/handler_config.hpp>
#include <userver/server/handlers/json_body_logging.hpp>
#include <userver/utils/algo.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/text_light.hpp>

#include <dynamic_config/variables/USERVER_HTTP_SERVER_LOGS.hpp>

USERVER_NAMESPACE_BEGIN

namespace server::handlers::impl {
namespace {

using ::dynamic_config::userver_http_server_logs::BodyMasking;
using GeneratedListMode = decltype(BodyMasking::list_mode);

formats::json::MaskingListMode ConvertListMode(GeneratedListMode mode) {
    switch (mode) {
        case GeneratedListMode::kBlacklist:
            return formats::json::MaskingListMode::kBlacklist;
        case GeneratedListMode::kWhitelist:
            return formats::json::MaskingListMode::kWhitelist;
    }
    UINVARIANT(false, "Unexpected HTTP body masking list mode");
}

std::optional<formats::json::MaskingRules> CompileRules(std::optional<BodyMasking> config) {
    if (!config) {
        return std::nullopt;
    }
    return formats::json::MaskingRules{
        config->paths,
        {.mode = ConvertListMode(config->list_mode), .stub = std::move(config->stub)}
    };
}

HttpServerLogs ParseHttpServerLogs(const dynamic_config::DocsMap& docs) {
    auto config = ::dynamic_config::USERVER_HTTP_SERVER_LOGS.Parse(docs);
    HttpServerLogs result;
    for (auto& [handler_lookup_name, handler_config] : config.extra) {
        result.emplace(
            handler_lookup_name,
            HandlerLoggingConfig{
                {handler_config.request_body_size_log_limit,
                 CompileRules(std::move(handler_config.json_request_body_masking))},
                {handler_config.response_body_size_log_limit,
                 CompileRules(std::move(handler_config.json_response_body_masking))}
            }
        );
    }
    return result;
}

}  // namespace

const dynamic_config::Key<HttpServerLogs> kHttpServerLogs{dynamic_config::impl::InternalTag{}, &ParseHttpServerLogs};

}  // namespace server::handlers::impl

namespace server::handlers {

namespace {

const impl::HandlerLoggingConfig* FindDynamicConfig(
    const dynamic_config::Snapshot& snapshot,
    const HandlerConfig& config,
    const JsonBodyLoggingOptions& options
) {
    const auto handler_lookup_name = options.handler_name_override.value_or(config.GetLowCardinalityRequestPath());
    return utils::FindOrNullptr(snapshot[impl::kHttpServerLogs], handler_lookup_name);
}

std::string FormatMaskedBody(formats::json::MaskedJson result, std::size_t input_size, std::size_t limit) {
    std::string_view suffix_label;
    switch (result.status) {
        case formats::json::MaskingStatus::kSuccess:
            return std::move(result.text);
        case formats::json::MaskingStatus::kLimitReached:
            suffix_label = "truncated";
            break;
        case formats::json::MaskingStatus::kParseError:
            suffix_label = "JSON parsing error";
            break;
    }

    auto suffix = fmt::format(FMT_COMPILE("...({}, total {} bytes)"), suffix_label, input_size);
    suffix.resize(std::min(limit, suffix.size()));
    result.text.resize(std::min(result.text.size(), limit - suffix.size()));
    utils::text::utf8::TrimTruncatedEnding(result.text);
    result.text += suffix;
    return std::move(result.text);
}

template <typename String>
std::string MaskBodyForLogging(
    String&& body,
    const impl::BodyLoggingConfig* dynamic_config,
    const std::optional<formats::json::MaskingRules>& static_rules,
    std::size_t static_limit
) {
    const auto* dynamic_rules = dynamic_config && dynamic_config->rules ? &*dynamic_config->rules : nullptr;
    if (!static_rules && !dynamic_rules) {
        return std::forward<String>(body);
    }
    const auto limit = dynamic_config ? dynamic_config->limit.value_or(static_limit) : static_limit;
    if (body.empty() || limit == 0) {
        return {};
    }
    try {
        formats::json::MaskedJson result;
        if (static_rules && dynamic_rules) {
            result = formats::json::MaskJson(body, *static_rules, *dynamic_rules, limit);
        } else {
            const auto& rules = static_rules ? *static_rules : *dynamic_rules;
            result = formats::json::MaskJson(body, rules, limit);
        }
        return FormatMaskedBody(std::move(result), body.size(), limit);
    } catch (const std::exception&) {
        return "<error masking JSON body>";
    }
}

}  // namespace

std::string MaskJsonRequestBodyForLogging(
    const std::string& body,
    const dynamic_config::Snapshot& snapshot,
    const HandlerConfig& config,
    JsonBodyLoggingOptions options
) {
    const auto* dynamic_config = FindDynamicConfig(snapshot, config, options);
    return MaskBodyForLogging(
        body,
        dynamic_config ? &dynamic_config->request : nullptr,
        config.json_request_body_masking,
        config.request_body_size_log_limit
    );
}

std::string MaskJsonRequestBodyForLogging(
    std::string&& body,
    const dynamic_config::Snapshot& snapshot,
    const HandlerConfig& config,
    JsonBodyLoggingOptions options
) {
    const auto* dynamic_config = FindDynamicConfig(snapshot, config, options);
    return MaskBodyForLogging(
        std::move(body),
        dynamic_config ? &dynamic_config->request : nullptr,
        config.json_request_body_masking,
        config.request_body_size_log_limit
    );
}

std::string MaskJsonResponseBodyForLogging(
    const std::string& body,
    const dynamic_config::Snapshot& snapshot,
    const HandlerConfig& config,
    JsonBodyLoggingOptions options
) {
    const auto* dynamic_config = FindDynamicConfig(snapshot, config, options);
    return MaskBodyForLogging(
        body,
        dynamic_config ? &dynamic_config->response : nullptr,
        config.json_response_body_masking,
        config.response_data_size_log_limit
    );
}

std::string MaskJsonResponseBodyForLogging(
    std::string&& body,
    const dynamic_config::Snapshot& snapshot,
    const HandlerConfig& config,
    JsonBodyLoggingOptions options
) {
    const auto* dynamic_config = FindDynamicConfig(snapshot, config, options);
    return MaskBodyForLogging(
        std::move(body),
        dynamic_config ? &dynamic_config->response : nullptr,
        config.json_response_body_masking,
        config.response_data_size_log_limit
    );
}

}  // namespace server::handlers

USERVER_NAMESPACE_END
