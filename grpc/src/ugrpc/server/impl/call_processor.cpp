#include <userver/ugrpc/server/impl/call_processor.hpp>

#include <exception>
#include <string>

#include <userver/logging/log.hpp>
#include <userver/tracing/tags.hpp>
#include <userver/utils/algo.hpp>

#include <userver/ugrpc/impl/statistics_scope.hpp>
#include <userver/ugrpc/impl/to_string.hpp>
#include <userver/ugrpc/server/impl/service_internals.hpp>
#include <userver/ugrpc/status_codes.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::server::impl {

void ReportFinished(const grpc::Status& status, CallState& state) noexcept {
    try {
        state.statistics_scope.OnExplicitFinish(status.error_code());
        auto& span = state.GetSpan();
        span.AddNonInheritableTag(tracing::kGrpcCode, std::string(ugrpc::ToStringView(status.error_code())));
        if (!status.ok()) {
            span.AddNonInheritableTag(tracing::kErrorFlag, true);
            span.AddNonInheritableTag(tracing::kErrorMessage, status.error_message());
            const auto default_error_log_level =
                IsServerError(status.error_code()) ? logging::Level::kError : logging::Level::kWarning;
            const auto error_log_level = utils::FindOrDefault(
                state.tracing_config.status_codes_log_level,
                status.error_code(),
                default_error_log_level
            );
            span.SetLogLevel(error_log_level);
        }
    } catch (const std::exception& ex) {
        LOG_ERROR() << "Error in ReportFinished: " << ex;
    }
}

void ReportInterrupted(CallState& state) noexcept {
    try {
        state.statistics_scope.OnNetworkError();
        auto& span = state.GetSpan();
        span.AddNonInheritableTag(tracing::kErrorFlag, true);
        span.AddNonInheritableTag(
            tracing::kErrorMessage,
            "Call is interrupted before it was finished and response with status code was sent (it is not a server "
            "error, most likely client cancelled the call because the result is not needed anymore)"
        );
        span.SetLogLevel(logging::Level::kWarning);
    } catch (const std::exception& ex) {
        LOG_ERROR() << "Error in ReportInterrupted: " << ex;
    }
}

}  // namespace ugrpc::server::impl

USERVER_NAMESPACE_END
