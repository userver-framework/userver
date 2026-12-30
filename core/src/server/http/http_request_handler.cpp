#include "http_request_handler.hpp"

#include <chrono>
#include <stdexcept>

#include <fmt/ranges.h>

#include <server/handlers/http_handler_base_statistics.hpp>
#include <server/handlers/http_server_settings.hpp>
#include <server/http/http_response_impl.hpp>
#include <server/request/task_inherited_request_impl.hpp>
#include <server/server_config.hpp>
#include <userver/components/statistics_storage.hpp>
#include <userver/dynamic_config/storage/component.hpp>
#include <userver/dynamic_config/value.hpp>
#include <userver/engine/async.hpp>
#include <userver/http/common_headers.hpp>
#include <userver/logging/access_tskv_log_extra.hpp>
#include <userver/logging/component.hpp>
#include <userver/logging/impl/access_tskv_log_extra_registry.hpp>
#include <userver/server/http/http_request.hpp>
#include <userver/server/http/http_response.hpp>
#include <userver/server/request/request_context.hpp>
#include <userver/server/request/task_inherited_request.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/fast_scope_guard.hpp>
#include <userver/utils/impl/internal_tag.hpp>
#include <userver/utils/statistics/metric_tag.hpp>
#include <userver/utils/statistics/rate_counter.hpp>

#include <dynamic_config/variables/USERVER_RPS_CCONTROL_CUSTOM_STATUS.hpp>

USERVER_NAMESPACE_BEGIN

namespace server::http {

HttpRequestHandler::HttpRequestHandler(
    const components::ComponentContext& component_context,
    const ServerConfig& config,
    const logging::impl::AccessTskvLogExtraRegistry& access_tskv_registry,
    bool is_monitor,
    ErrorPages error_pages
)
    : access_tskv_registry_(access_tskv_registry),
      ratelimit_reason_key_(access_tskv_registry.GetFieldKey("upstream_http_x_yataxi_ratelimit_reason")),
      ratelimited_by_key_(access_tskv_registry.GetFieldKey("upstream_http_x_yataxi_ratelimited_by")),
      is_monitor_(is_monitor),
      server_name_(config.server_name),
      allow_set_response_ratelimited_by_(config.allow_set_response_ratelimited_by),
      error_pages_(std::move(error_pages)),
      rate_limit_(utils::TokenBucket::MakeUnbounded()),
      metrics_(component_context.FindComponent<components::StatisticsStorage>().GetMetricsStorage()),
      config_source_(component_context.FindComponent<components::DynamicConfig>().GetSource())
{
    auto& logging_component = component_context.FindComponent<components::Logging>();

    if (config.logger_access && !config.logger_access->empty()) {
        logger_access_ = logging_component.GetTextLogger(*config.logger_access);
    } else {
        LOG_INFO() << "Access log is disabled";
    }

    if (config.logger_access_tskv && !config.logger_access_tskv->empty()) {
        logger_access_tskv_ = logging_component.GetTextLogger(*config.logger_access_tskv);
    } else {
        LOG_INFO() << "Access_tskv log is disabled";
    }
}

engine::TaskWithResult<void> HttpRequestHandler::StartFailsafeTask(std::shared_ptr<http::HttpRequest> http_request
) const {
    const auto* handler = http_request->GetHttpHandler();

    // Neither the handler nor the middlewares run on this path, so the error
    // pages are the only way to customize the response the server reports here.
    return engine::AsyncNoTracing([request = std::move(http_request), handler, error_pages = &error_pages_]() {
        if (handler) {
            handler->ReportMalformedRequest(*request);
        }
        auto& response = GetHttpResponseImpl(*request);
        if (const auto* error_page = error_pages->Find(response.GetStatus())) {
            ApplyErrorPage(*error_page, response);
        }
        response.SetHeadersEnd();
        response.SetReady();
    });
}

namespace {

utils::statistics::MetricTag<std::atomic<size_t>> kCcStatusCodeIsCustom{
    "congestion-control.rps.is-custom-status-activated"
};
const utils::statistics::MetricTag<utils::statistics::RateCounter> kCcRejected429{"congestion-control.rps.rejected-429"
};

}  // namespace

bool HttpRequestHandler::CheckRequestAdmission(HttpRequest& http_request) const {
    const auto* handler = http_request.GetHttpHandler();
    UASSERT(handler);
    auto& http_response = GetHttpResponseImpl(http_request);
    const auto throttling_enabled = handler->GetConfig().throttling_enabled;

    if (throttling_enabled && http_response.IsLimitReached()) {
        http_response.SetThrottleReason(
            "Too many pending responses",
            std::string{USERVER_NAMESPACE::http::headers::ratelimit_reason::kMaxPendingResponses}
        );

        http_request.SetResponseStatus(HttpStatus::kTooManyRequests);
        GetHttpResponseImpl(http_request).SetReady();
        LOG_LIMITED_ERROR()
            << "Request throttled (too many pending responses, "
               "limit via 'server.max_response_size_in_flight')";
        return false;
    }

    if (throttling_enabled && !rate_limit_.Obtain()) {
        const auto config = config_source_.GetSnapshot();
        auto config_var = config[::dynamic_config::USERVER_RPS_CCONTROL_CUSTOM_STATUS];
        const auto& delta = config_var.max_time_ms;

        auto status = HttpStatus::kTooManyRequests;
        if (cc_enabled_tp_.load() > std::chrono::steady_clock::now() - delta) {
            status = static_cast<http::HttpStatus>(config_var.initial_status_code);
            metrics_->GetMetric(kCcStatusCodeIsCustom) = 1;
        } else {
            status = cc_status_code_.load();
            metrics_->GetMetric(kCcStatusCodeIsCustom) = 0;
        }

        if (status == HttpStatus::kTooManyRequests) {
            ++metrics_->GetMetric(kCcRejected429);
        }

        http_response.SetThrottleReason(
            "congestion-control",
            std::string{USERVER_NAMESPACE::http::headers::ratelimit_reason::kCC}
        );

        http_response.SetStatus(status);
        http_response.SetReady();

        LOG_LIMITED_ERROR()
            << "Request throttled (congestion control, "
               "limit via USERVER_RPS_CCONTROL and USERVER_RPS_CCONTROL_ENABLED), "
            << "limit=" << rate_limit_.GetRatePs() << "/sec, "
            << "handler=" << handler->HandlerName() << ", status_code=" << static_cast<size_t>(status);

        return false;
    }

    return true;
}

engine::TaskWithResult<void> HttpRequestHandler::StartRequestTask(std::shared_ptr<http::HttpRequest> http_request
) const {
    auto& http_response = GetHttpResponseImpl(*http_request);
    http_response.AllowSetResponseRatelimitedBy(allow_set_response_ratelimited_by_);
    http_response.SetHeader(USERVER_NAMESPACE::http::headers::kServer, server_name_);
    if (http_response.IsReady()) {
        // Request is broken somehow, user handler must not be called
        return StartFailsafeTask(std::move(http_request));
    }

    if (new_request_hook_) {
        new_request_hook_(http_request);
    }

    auto* task_processor = http_request->GetTaskProcessor();
    const auto* handler = http_request->GetHttpHandler();
    if (!task_processor || !handler) {
        // No handler found, response status is already set
        // by HttpRequestConstructor::CheckStatus
        return StartFailsafeTask(std::move(http_request));
    }
    if (!CheckRequestAdmission(*http_request)) {
        // Rejected requests do not run the middleware pipeline.
        AddThrottleAccessLogFields(*http_request);
        return StartFailsafeTask(std::move(http_request));
    }
    const auto throttling_enabled = handler->GetConfig().throttling_enabled;

    auto payload = [request = std::move(http_request), handler] {
        auto& context = request->GetContext(utils::impl::InternalTag{});
        // A WebSocket handler still needs the data after the HTTP middleware pipeline returns.
        const utils::FastScopeGuard reset_handler_data{[&request, &context]() noexcept {
            if (!request->IsUpgradeWebsocket()) {
                context.ResetHandlerData(utils::impl::InternalTag{});
            }
        }};

        server::request::kTaskInheritedRequest.Set(std::static_pointer_cast<HttpRequest>(request));
        handler->PrepareAndHandleRequest(*request, context);

        const auto now = std::chrono::steady_clock::now();
        GetHttpResponseImpl(*request).SetReady(now);
    };

    if (!is_monitor_ && throttling_enabled) {
        return engine::AsyncNoTracing(*task_processor, std::move(payload));
    } else {
        return engine::CriticalAsyncNoTracing(*task_processor, std::move(payload));
    }
}  // namespace http

void HttpRequestHandler::DisableAddHandler() { handler_info_index_.SetRegistrationFinished(); }

void HttpRequestHandler::AddThrottleAccessLogFields(HttpRequest& request) const {
    const auto& response = request.GetHttpResponse();
    auto& log_extra = request.GetContext(utils::impl::InternalTag{}).GetAccessTskvLogExtra();

    if (!ratelimit_reason_key_.IsUnknown()) {
        if (const auto reason_opt = response.TryGetHeader(USERVER_NAMESPACE::http::headers::kXYaTaxiRatelimitReason)) {
            log_extra.AddField(ratelimit_reason_key_, reason_opt.value());
        }
    }

    if (!ratelimited_by_key_.IsUnknown()) {
        if (const auto by_opt = response.TryGetHeader(USERVER_NAMESPACE::http::headers::kXYaTaxiRatelimitedBy)) {
            log_extra.AddField(ratelimited_by_key_, by_opt.value());
        }
    }
}

void HttpRequestHandler::AddHandler(const handlers::HttpHandlerBase& handler, engine::TaskProcessor& task_processor) {
    if (is_monitor_ != handler.IsMonitor()) {
        throw std::runtime_error(
            std::string("adding ") + (handler.IsMonitor() ? "" : "non-") + "monitor handler to " +
            (is_monitor_ ? "" : "non-") + "monitor HttpRequestHandler"
        );
    }
    handler_info_index_.AddHandler(handler, task_processor);
}

bool HttpRequestHandler::IsAddHandlerDisabled() const noexcept { return handler_info_index_.IsRegistrationFinished(); }

const HandlerInfoIndex& HttpRequestHandler::GetHandlerInfoIndex() const { return handler_info_index_; }

void HttpRequestHandler::SetNewRequestHook(NewRequestHook hook) { new_request_hook_ = std::move(hook); }

void HttpRequestHandler::SetRpsRatelimit(std::optional<size_t> rps) {
    if (rps) {
        if (rate_limit_.IsUnbounded()) {
            cc_enabled_tp_.store(std::chrono::steady_clock::now());
            metrics_->GetMetric(kCcStatusCodeIsCustom) = 0;
        }

        const auto rps_val = *rps;
        if (rps_val > 0) {
            rate_limit_.SetMaxSize(rps_val);
            rate_limit_.SetRefillPolicy({1, utils::TokenBucket::Duration{std::chrono::seconds(1)} / rps_val});
        } else {
            rate_limit_.SetMaxSize(0);
        }
    } else {
        rate_limit_.SetMaxSize(1);  // in case it was zero
        rate_limit_.SetInstantRefillPolicy();
    }
}

void HttpRequestHandler::SetRpsRatelimitStatusCode(HttpStatus status_code) {
    LOG_DEBUG() << "CC status code changed to " << static_cast<int>(status_code);
    cc_status_code_ = status_code;
}

}  // namespace server::http

USERVER_NAMESPACE_END
