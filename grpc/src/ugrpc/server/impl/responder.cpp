#include <userver/ugrpc/server/impl/responder.hpp>

#include <optional>
#include <ranges>

#include <fmt/format.h>

#include <userver/utils/assert.hpp>

#include <userver/ugrpc/impl/statistics_storage.hpp>
#include <userver/ugrpc/server/impl/exceptions.hpp>
#include <userver/ugrpc/server/middlewares/base.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::server::impl {

grpc::Status MakeUninitializedResponseStatus(const google::protobuf::Message& response) {
    return {
        grpc::StatusCode::INTERNAL,
        fmt::format(
            "Cannot send uninitialized protobuf message '{}': missing required fields: {}",
            response.GetTypeName(),
            response.InitializationErrorString()
        ),
    };
}

void ValidateResponseIsInitialized(const google::protobuf::Message& response) {
    if (response.IsInitialized()) {
        return;
    }

    throw ErrorWithStatus{MakeUninitializedResponseStatus(response)};
}

std::unique_lock<engine::SingleWaitingTaskMutex> ResponderBase::TakeMutexIfBidirectional() {
    if (RpcType::kBidiStreaming == state_.rpc_type) {
        // In stream -> stream RPCs, Recv and Send hooks will naturally run in parallel.
        // However, this can cause data races when:
        // * accessing StorageContext;
        // * accessing Span (AddTag);
        // * accessing ServerContext (e.g. setting metadata);
        //
        // For now, this mutex lock mitigates most of these issues.
        // There is still some data race potential remaining:
        // * if a PostRecvMessage hook writes to StorageContext and user Send task reads from the same key in parallel,
        //   or vice versa, or same with PreSendMessage hook;
        // * if user code sets metadata in ServerContext in parallel with a PostRecvMessage or PreSendMessage middleware
        //   hook.
        return std::unique_lock(mutex_);
    }
    return {};
}

void ResponderBase::SetRequestSizeBytes(std::size_t size) noexcept { state_.latest_request_size_bytes = size; }

void ResponderBase::SetResponseSizeBytes(std::size_t size) noexcept { state_.latest_response_size_bytes = size; }

void ResponderBase::ApplyRequestHook(google::protobuf::Message& request) {
    auto lock = TakeMutexIfBidirectional();
    std::optional<grpc::Status> status;
    MiddlewareCallContext middleware_call_context{utils::impl::InternalTag{}, state_, status};
    for (const auto& middleware : state_.middlewares) {
        middleware->PostRecvMessage(middleware_call_context, request);
        if (status) {
            // MiddlewareCallContext::SetError only stores error statuses.
            UASSERT(!status->ok());
            throw impl::MiddlewareRpcInterruptionError(std::move(*status));
        }
    }
}

void ResponderBase::ApplyResponseHook(google::protobuf::Message& response) {
    auto lock = TakeMutexIfBidirectional();
    std::optional<grpc::Status> status;
    MiddlewareCallContext middleware_call_context{utils::impl::InternalTag{}, state_, status};
    for (const auto& middleware : std::views::reverse(state_.middlewares)) {
        middleware->PreSendMessage(middleware_call_context, response);
        if (status) {
            // MiddlewareCallContext::SetError only stores error statuses.
            UASSERT(!status->ok());
            throw impl::MiddlewareRpcInterruptionError(std::move(*status));
        }
    }
}

}  // namespace ugrpc::server::impl

USERVER_NAMESPACE_END
