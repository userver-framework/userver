#include <userver/server/handlers/handler_config.hpp>

#include <fmt/format.h>

#include <server/server_config.hpp>

#include <server/http/parse_http_status.hpp>
#include <userver/formats/json/masking.hpp>
#include <userver/formats/parse/common_containers.hpp>
#include <userver/logging/level_serialization.hpp>

USERVER_NAMESPACE_BEGIN

namespace server::handlers {

namespace {

const std::string kFallbackHandlerPath{"<fallback>"};

std::optional<formats::json::MaskingRules> ParseBodyMasking(const yaml_config::YamlConfig& yaml) {
    if (yaml.IsMissing()) {
        return std::nullopt;
    }

    const auto mode_name = yaml["list_mode"].As<std::string>("blacklist");
    formats::json::MaskingListMode mode;
    if (mode_name == "blacklist") {
        mode = formats::json::MaskingListMode::kBlacklist;
    } else if (mode_name == "whitelist") {
        mode = formats::json::MaskingListMode::kWhitelist;
    } else {
        throw std::runtime_error(fmt::format(
            "Invalid JSON masking list_mode '{}' at {}: expected blacklist or whitelist",
            mode_name,
            yaml.GetPath()
        ));
    }

    return formats::json::MaskingRules{
        yaml["paths"].As<std::vector<formats::json::MaskingPath>>(),
        {.mode = mode, .stub = yaml["stub"].As<std::optional<std::string>>()}
    };
}

}  // namespace

UrlTrailingSlashOption Parse(const yaml_config::YamlConfig& yaml, formats::parse::To<UrlTrailingSlashOption>) {
    const auto& value = yaml.As<std::string>();
    if (value == "both") {
        return UrlTrailingSlashOption::kBoth;
    }
    if (value == "strict-match") {
        return UrlTrailingSlashOption::kStrictMatch;
    }
    throw std::runtime_error("can't parse UrlTrailingSlashOption from '" + value + '\'');
}

FallbackHandler Parse(const yaml_config::YamlConfig& yaml, formats::parse::To<FallbackHandler>) {
    const auto& value = yaml.As<std::string>();
    return FallbackHandlerFromString(value);
}

HandlerConfig ParseHandlerConfigsWithDefaults(
    const yaml_config::YamlConfig& value,
    const server::ServerConfig& server_config,
    bool is_monitor
) {
    HandlerConfig config;

    request::HttpRequestConfig handler_defaults{};
    if (!is_monitor) {
        handler_defaults = server_config.listener.handler_defaults;
    } else if (server_config.monitor_listener.has_value()) {
        handler_defaults = server_config.monitor_listener->handler_defaults;
    }

    {
        auto opt_path = value["path"].As<std::optional<std::string>>();
        const auto opt_fallback = value["as_fallback"].As<std::optional<FallbackHandler>>();

        if (!opt_path == !opt_fallback) {
            throw std::runtime_error(fmt::format(
                "Expected 'path' or 'as_fallback' at {}, but {} provided",
                value.GetPath(),
                (!opt_path) ? "none" : "both"
            ));
        }

        if (opt_path) {
            config.path = std::move(*opt_path);
        } else {
            config.path = *opt_fallback;
        }
    }

    config.task_processor = value["task_processor"].As<std::optional<std::string>>();
    config.method = value["method"].As<std::string>();
    config.request_config.max_request_size = value["max_request_size"].As<size_t>(handler_defaults.max_request_size);
    config.request_config.max_headers_size = value["max_headers_size"].As<size_t>(handler_defaults.max_headers_size);
    config.request_config
        .parse_args_from_body = value["parse_args_from_body"].As<bool>(handler_defaults.parse_args_from_body);
    config.auth = value["auth"].As<std::optional<auth::HandlerAuthConfig>>();
    config.url_trailing_slash = value["url_trailing_slash"].As<UrlTrailingSlashOption>(UrlTrailingSlashOption::kDefault
    );
    config.max_requests_in_flight = value["max_requests_in_flight"].As<std::optional<size_t>>();
    config.request_body_size_log_limit =
        value["request_body_size_log_limit"].As<size_t>(handler_defaults.request_body_size_log_limit);
    config.request_headers_size_log_limit =
        value["request_headers_size_log_limit"].As<size_t>(handler_defaults.request_headers_size_log_limit);
    config.response_data_size_log_limit =
        value["response_data_size_log_limit"].As<size_t>(handler_defaults.response_data_size_log_limit);
    config.max_requests_per_second = value["max_requests_per_second"].As<std::optional<size_t>>();
    config.decompress_request = value["decompress_request"].As<bool>(true);
    config.throttling_enabled = value["throttling_enabled"].As<bool>(true);
    config.set_response_server_hostname = value["set-response-server-hostname"].As<std::optional<bool>>();

    config.response_body_stream = value["response-body-stream"].As<bool>(false);

    if (config.max_requests_per_second && config.max_requests_per_second.value() <= 0) {
        throw std::runtime_error(
            "max_requests_per_second should be greater than 0, current value is " +
            std::to_string(config.max_requests_per_second.value())
        );
    }

    config.set_tracing_headers = value["set_tracing_headers"].As<bool>(handler_defaults.set_tracing_headers);

    config.deadline_propagation_enabled =
        value["deadline_propagation_enabled"].As<bool>(handler_defaults.deadline_propagation_enabled);

    config.deadline_propagation_prefer_timestamp =
        value["deadline_propagation_prefer_timestamp"].As<bool>(handler_defaults.deadline_propagation_prefer_timestamp);

    config.deadline_expired_status_code =
        value["deadline_expired_status_code"].As<http::HttpStatus>(handler_defaults.deadline_expired_status_code);

    config.enable_write_statistics = value["enable_write_statistics"].As<bool>(config.enable_write_statistics);
    config.always_log_request_span = value["always-log-request-span"].As<bool>(false);

    config.json_request_body_masking = ParseBodyMasking(value["json_request_body_masking"]);
    config.json_response_body_masking = ParseBodyMasking(value["json_response_body_masking"]);

    return config;
}

const std::string& HandlerConfig::GetLowCardinalityRequestPath() const {
    return utils::Visit(
        path,
        [](const std::string& path) -> const std::string& { return path; },
        [](const FallbackHandler&) -> const std::string& { return kFallbackHandlerPath; }
    );
}

}  // namespace server::handlers

USERVER_NAMESPACE_END
