#pragma once

#include <cstddef>
#include <exception>
#include <optional>
#include <utility>

#include <google/protobuf/message.h>
#include <grpcpp/support/status.h>

#include <userver/server/handlers/exceptions.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/optional_ref.hpp>

#include <userver/ugrpc/server/exceptions.hpp>
#include <userver/ugrpc/server/impl/call_state.hpp>
#include <userver/ugrpc/server/impl/exceptions.hpp>
#include <userver/ugrpc/server/impl/responder.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::server::impl {

enum class ErrorReporting { kOn, kOff };

grpc::Status ReportCustomError(
    const USERVER_NAMESPACE::server::handlers::CustomHandlerException& ex,
    CallState& state,
    ErrorReporting error_reporting
) noexcept;

grpc::Status ReportHandlerError(const std::exception& ex, CallState& state, ErrorReporting error_reporting);

grpc::Status ReportUnexpectedError(CallState& state, ErrorReporting error_reporting) noexcept;

class CallHooks final {
public:
    explicit CallHooks(CallState& call_state) noexcept : call_state_(call_state) {}

    void RunPreCallStart(std::optional<grpc::Status>& status) noexcept;

    void RunOnCallStart(
        std::optional<grpc::Status>& status,
        const ResponderBase& responder,
        utils::OptionalRef<google::protobuf::Message> initial_request
    );

    template <typename Handler>
    void RunHandler(std::optional<grpc::Status>& status, const ResponderBase& responder, Handler&& handler);

    void RunPreFinishHooks(
        std::optional<grpc::Status>& status,
        const ResponderBase& responder,
        utils::OptionalRef<google::protobuf::Message> response
    );

    void RunOnCallFinish(const std::optional<grpc::Status>& status) noexcept;

    void RunPostCallFinish(const std::optional<grpc::Status>& status) noexcept;

private:
    template <typename Func>
    [[nodiscard]] std::optional<grpc::Status> RunWithCatch(
        utils::OptionalRef<const ResponderBase> responder,
        ErrorReporting error_reporting,
        Func&& func
    );

    template <typename Func>
    void RunAndUpdateStatus(
        std::optional<grpc::Status>& status,
        utils::OptionalRef<const ResponderBase> responder,
        Func&& func
    );

    CallState& call_state_;
    std::size_t pre_call_start_hook_called_{0};
    std::size_t on_call_start_hook_called_{0};
};

template <typename Handler>
void CallHooks::RunHandler(std::optional<grpc::Status>& status, const ResponderBase& responder, Handler&& handler) {
    UASSERT(!status);
    RunAndUpdateStatus(status, responder, std::forward<Handler>(handler));
}

template <typename Func>
[[nodiscard]] std::optional<grpc::Status> CallHooks::RunWithCatch(
    utils::OptionalRef<const ResponderBase> responder,
    ErrorReporting error_reporting,
    Func&& func
) {
    try {
        std::forward<Func>(func)();
    } catch (MiddlewareRpcInterruptionError& ex) {
        return ex.ExtractStatus();
    } catch (ErrorWithStatus& ex) {
        if (ex.GetStatus().ok()) {
            return grpc::Status{grpc::StatusCode::INTERNAL, "ErrorWithStatus requires a non-OK status"};
        }
        return ex.ExtractStatus();
    } catch (const USERVER_NAMESPACE::server::handlers::CustomHandlerException& ex) {
        return impl::ReportCustomError(ex, call_state_, error_reporting);
    } catch (const RpcInterruptedError&) {
        if (responder && responder->IsInterrupted()) {
            return std::nullopt;
        }
        return grpc::Status{grpc::StatusCode::INTERNAL, "Unexpected RPC interruption"};
    } catch (const std::exception& ex) {
        return impl::ReportHandlerError(ex, call_state_, error_reporting);
    } catch (...) {
        return impl::ReportUnexpectedError(call_state_, error_reporting);
    }
    return std::nullopt;
}

template <typename Func>
void CallHooks::RunAndUpdateStatus(
    std::optional<grpc::Status>& status,
    utils::OptionalRef<const ResponderBase> responder,
    Func&& func
) {
    if (auto result = RunWithCatch(responder, ErrorReporting::kOn, std::forward<Func>(func))) {
        status = std::move(*result);
    }
}

}  // namespace ugrpc::server::impl

USERVER_NAMESPACE_END
