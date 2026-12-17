#include <userver/ugrpc/server/impl/call_hooks.hpp>

#include <algorithm>
#include <exception>
#include <iterator>
#include <optional>

#include <fmt/format.h>

#include <userver/engine/task/cancel.hpp>
#include <userver/engine/task/current_task.hpp>
#include <userver/logging/log.hpp>
#include <userver/server/handlers/exceptions.hpp>
#include <userver/tracing/tags.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/impl/internal_tag.hpp>

#include <userver/ugrpc/server/impl/async_methods.hpp>
#include <userver/ugrpc/server/impl/call_state.hpp>
#include <userver/ugrpc/server/impl/error_code.hpp>
#include <userver/ugrpc/server/middlewares/base.hpp>
#include <userver/ugrpc/status_codes.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::server::impl {

namespace {

bool IsTaskCancelled() noexcept {
    return engine::current_task::IsTaskProcessorThread() && engine::current_task::ShouldCancel();
}

logging::Level AdjustLogLevelForCancellations(logging::Level level) {
    return IsTaskCancelled() ? std::min(level, logging::Level::kWarning) : level;
}

}  // namespace

grpc::Status ReportCustomError(
    const USERVER_NAMESPACE::server::handlers::CustomHandlerException& ex,
    CallState& state,
    ErrorReporting error_reporting
) noexcept {
    try {
        grpc::Status status{CustomStatusToGrpc(ex.GetCode()), ex.GetExternalErrorBody()};
        if (error_reporting == ErrorReporting::kOff) {
            return status;
        }

        const auto log_level = AdjustLogLevelForCancellations(
            IsServerError(status.error_code()) ? logging::Level::kError : logging::Level::kWarning
        );
        LOG(log_level) << "Error in " << state.call_name << ": " << ex;
        if (state.HasSpan()) {
            auto& span = state.GetSpan();
            span.AddNonInheritableTag(tracing::kErrorFlag, true);
            span.AddNonInheritableTag(tracing::kErrorMessage, ex.what());
            span.SetLogLevel(log_level);
        }
        return status;
    } catch (const std::exception& new_ex) {
        if (error_reporting == ErrorReporting::kOn) {
            LOG_ERROR() << "Error in ReportCustomError: " << new_ex;
        }
        return grpc::Status{grpc::StatusCode::INTERNAL, ""};
    }
}

grpc::Status ReportHandlerError(const std::exception& ex, CallState& state, ErrorReporting error_reporting) {
    if (error_reporting == ErrorReporting::kOff) {
        return grpc::Status{grpc::StatusCode::UNKNOWN, ex.what()};
    }

    try {
        const auto log_level = AdjustLogLevelForCancellations(logging::Level::kError);
        LOG(log_level) << "Uncaught exception in '" << state.call_name << "': " << ex;
        if (state.HasSpan()) {
            auto& span = state.GetSpan();
            span.AddNonInheritableTag(tracing::kErrorFlag, true);
            span.AddNonInheritableTag(tracing::kErrorMessage, ex.what());
            span.SetLogLevel(log_level);
        }
        return kUnknownErrorStatus;
    } catch (const std::exception& new_ex) {
        LOG_ERROR() << "Error in ReportHandlerError: " << new_ex;
        return grpc::Status{grpc::StatusCode::INTERNAL, ""};
    }
}

grpc::Status ReportUnexpectedError(CallState& state, ErrorReporting error_reporting) noexcept {
    try {
        if (error_reporting == ErrorReporting::kOn) {
            const auto log_level = AdjustLogLevelForCancellations(logging::Level::kError);
            LOG(log_level) << "Uncaught unexpected exception in '" << state.call_name << "'";
            if (state.HasSpan()) {
                auto& span = state.GetSpan();
                span.AddNonInheritableTag(tracing::kErrorFlag, true);
                span.AddNonInheritableTag(
                    tracing::kErrorMessage,
                    fmt::format("Unexpected exception in '{}' (task cancellation?)", state.call_name)
                );
                span.SetLogLevel(log_level);
            }
        }
        return IsTaskCancelled() ? grpc::Status::CANCELLED : kUnknownErrorStatus;
    } catch (const std::exception& new_ex) {
        if (error_reporting == ErrorReporting::kOn) {
            LOG_ERROR() << "Error in ReportUnexpectedError: " << new_ex;
        }
        return grpc::Status{grpc::StatusCode::INTERNAL, ""};
    }
}

void CallHooks::RunPreCallStart(std::optional<grpc::Status>& status) noexcept {
    MiddlewareCallContext context{utils::impl::InternalTag{}, call_state_, status};

    for (const auto& middleware : call_state_.middlewares) {
        RunAndUpdateStatus(status, std::nullopt, [&middleware, &context] { middleware->PreCallStart(context); });
        if (status) {
            return;
        }
        ++pre_call_start_hook_called_;
    }
}

void CallHooks::RunOnCallStart(
    std::optional<grpc::Status>& status,
    const ResponderBase& responder,
    utils::OptionalRef<google::protobuf::Message> initial_request
) {
    MiddlewareCallContext context{utils::impl::InternalTag{}, call_state_, status};

    for (const auto& middleware : call_state_.middlewares) {
        RunAndUpdateStatus(status, responder, [&middleware, &context] { middleware->OnCallStart(context); });
        if (status) {
            return;
        }

        // This middleware is now eligible for OnCallFinish.
        ++on_call_start_hook_called_;
        if (initial_request) {
            RunAndUpdateStatus(status, responder, [&middleware, &context, initial_request] {
                middleware->PostRecvMessage(context, *initial_request);
            });
            if (status) {
                return;
            }
        }
    }
}

void CallHooks::RunPreFinishHooks(
    std::optional<grpc::Status>& status,
    const ResponderBase& responder,
    utils::OptionalRef<google::protobuf::Message> response
) {
    UASSERT(status.has_value());

    MiddlewareCallContext context{utils::impl::InternalTag{}, call_state_, status};
    const auto& middlewares = call_state_.middlewares;
    const auto rbegin = std::make_reverse_iterator(middlewares.begin() + on_call_start_hook_called_);

    for (auto it = rbegin; it != middlewares.rend(); ++it) {
        const auto& middleware = *it;
        if (response && status->ok()) {
            RunAndUpdateStatus(status, responder, [&middleware, &context, &response] {
                middleware->PreSendMessage(context, *response);
            });
        }
        RunAndUpdateStatus(status, responder, [&middleware, &context, &status] {
            middleware->PreSendStatus(context, *status);
        });
    }
}

void CallHooks::RunOnCallFinish(const std::optional<grpc::Status>& status) noexcept {
    std::optional<grpc::Status> ignored_status;
    MiddlewareCallContext context{utils::impl::InternalTag{}, call_state_, ignored_status};
    const auto& middlewares = call_state_.middlewares;
    const auto rbegin = std::make_reverse_iterator(middlewares.begin() + on_call_start_hook_called_);

    for (auto it = rbegin; it != middlewares.rend(); ++it) {
        const auto& middleware = *it;
        auto error = RunWithCatch(std::nullopt, ErrorReporting::kOff, [&middleware, &context, &status] {
            middleware->OnCallFinish(context, status);
        });
        if (error) {
            LOG_WARNING() << "Error in OnCallFinish: " << error->error_message();
        }
    }
}

void CallHooks::RunPostCallFinish(const std::optional<grpc::Status>& status) noexcept {
    std::optional<grpc::Status> ignored_status;
    MiddlewareCallContext context{utils::impl::InternalTag{}, call_state_, ignored_status};
    const auto& middlewares = call_state_.middlewares;
    const auto rbegin = std::make_reverse_iterator(middlewares.begin() + pre_call_start_hook_called_);

    for (auto it = rbegin; it != middlewares.rend(); ++it) {
        const auto& middleware = *it;
        auto error = RunWithCatch(std::nullopt, ErrorReporting::kOff, [&middleware, &context, &status] {
            middleware->PostCallFinish(context, status);
        });
        if (error) {
            LOG_WARNING() << "Error in PostCallFinish: " << error->error_message();
        }
    }
}

}  // namespace ugrpc::server::impl

USERVER_NAMESPACE_END
