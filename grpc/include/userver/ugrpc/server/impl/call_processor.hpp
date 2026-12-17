#pragma once

#include <optional>
#include <type_traits>
#include <utility>

#include <google/protobuf/message.h>
#include <grpcpp/support/status.h>

#include <userver/engine/task/cancel.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/fast_scope_guard.hpp>
#include <userver/utils/impl/internal_tag.hpp>
#include <userver/utils/optional_ref.hpp>

#include <userver/ugrpc/impl/message_serialization.hpp>
#include <userver/ugrpc/server/impl/call_hooks.hpp>
#include <userver/ugrpc/server/impl/call_state.hpp>
#include <userver/ugrpc/server/impl/call_traits.hpp>
#include <userver/ugrpc/server/impl/message_storage.hpp>
#include <userver/ugrpc/server/impl/responder.hpp>
#include <userver/ugrpc/server/result.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::server::impl {

void ReportFinished(const grpc::Status& status, CallState& state) noexcept;
void ReportInterrupted(CallState& state) noexcept;

template <typename T>
utils::OptionalRef<google::protobuf::Message> ToProtobufMessage(utils::OptionalRef<T> message) noexcept {
    if constexpr (std::is_base_of_v<google::protobuf::Message, T>) {
        if (message) {
            return *message;
        }
    }
    return std::nullopt;
}

template <typename Response>
void UnpackResult(
    Result<Response>&& result,
    std::optional<MessageStorage<Response>>& response,
    std::optional<grpc::Status>& status
) {
    if (result.IsSuccess()) {
        response.emplace(result.ExtractStorage(utils::impl::InternalTag{}));
        status = grpc::Status::OK;
    } else {
        status = result.ExtractErrorStatus();
    }
}

template <typename Response>
void UnpackResult(
    StreamingResult<Response>&& result,
    std::optional<MessageStorage<Response>>& response,
    std::optional<grpc::Status>& status
) {
    if (result.IsSuccess() && result.HasLastResponse()) {
        response.emplace(result.ExtractStorage(utils::impl::InternalTag{}));
    }
    status = result.ExtractStatus();
}

template <typename CallTraits>
void ValidateResponse(
    std::optional<MessageStorage<typename CallTraits::Response>>& response_storage,
    std::optional<grpc::Status>& status
) {
    auto response = response_storage ? utils::OptionalRef(response_storage->Get()) : std::nullopt;
    if constexpr (std::is_base_of_v<google::protobuf::Message, typename CallTraits::Response>) {
        if ((!status || status->ok()) && response.has_value() && !response->IsInitialized()) {
            status = MakeUninitializedResponseStatus(*response);
            response_storage.reset();
        }
    }
}

template <typename CallTraits>
[[nodiscard]] bool Finish(
    impl::Responder<CallTraits>& responder,
    utils::OptionalRef<typename CallTraits::Response> response,
    grpc::Status& status
) {
    if (status.ok()) {
        if constexpr (!IsSingleResponseMethod(CallTraits::kRpcType)) {
            if (response.has_value()) {
                return responder.Finish(*response, status);
            } else {
                return responder.Finish();
            }
        } else {
            UINVARIANT(response.has_value(), "response should not be empty");
            return responder.Finish(*response, status);
        }
    } else {
        return responder.FinishWithError(status);
    }
}

template <typename CallTraits>
void FinishInterrupted(impl::Responder<CallTraits>& responder) {
    grpc::Status status{grpc::Status::CANCELLED};
    [[maybe_unused]] const bool ok = responder.FinishWithError(status);
}

template <typename CallTraits>
class CallProcessor final {
public:
    using Responder = impl::Responder<CallTraits>;
    using Request = typename CallTraits::Request;
    using Response = typename CallTraits::Response;
    using SerializedInitialRequest = typename CallTraits::SerializedInitialRequest;
    using Context = typename CallTraits::Context;
    using ServiceBase = typename CallTraits::ServiceBase;
    using ServiceMethod = typename CallTraits::ServiceMethod;
    using RawResponder = typename CallTraits::RawResponder;

    CallProcessor(
        CallState& state,
        RawResponder& raw_responder,
        SerializedInitialRequest& serialized_initial_request,
        ServiceBase& service,
        ServiceMethod service_method
    )
        : state_(state),
          responder_(state_, raw_responder),
          serialized_initial_request_(serialized_initial_request),
          service_(service),
          service_method_(service_method)
    {}

    void ProcessCall(CallHooks& hooks) {
        auto scope_time = state_.GetSpan().CreateScopeTime("pre_call");
        std::optional<MessageStorage<Response>> response_storage;
        bool finished = false;

        // Run both finish hooks before destroying the response.
        const utils::FastScopeGuard post_finish_hooks_guard([this, &hooks, &finished]() noexcept {
            if (!finished) {
                status_.reset();
            }
            hooks.RunOnCallFinish(status_);
            hooks.RunPostCallFinish(status_);
        });

        DeserializeInitialRequest();

        if (!status_) {
            const auto initial_request =
                initial_request_storage_ ? utils::OptionalRef(initial_request_storage_->Get()) : std::nullopt;
            hooks.RunOnCallStart(status_, responder_, impl::ToProtobufMessage(initial_request));
        }

        // Don't keep the config snapshot for too long, especially for streaming RPCs.
        state_.config_snapshot.reset();
        scope_time.Reset("call");

        if (!engine::current_task::ShouldCancel() && !status_) {
            hooks.RunHandler(status_, responder_, [this, &response_storage] {
                auto result = CallHandler();
                impl::UnpackResult(std::move(result), response_storage, status_);
            });
            impl::ValidateResponse<CallTraits>(response_storage, status_);
        }

        if (!engine::current_task::ShouldCancel() && !responder_.IsInterrupted()) {
            UASSERT(status_.has_value());
            auto response = response_storage ? utils::OptionalRef(response_storage->Get()) : std::nullopt;
            scope_time.Reset("pre_finish");
            hooks.RunPreFinishHooks(status_, responder_, impl::ToProtobufMessage(response));
            scope_time.Reset("finish");
            finished = impl::Finish(responder_, response, *status_);
        } else {
            scope_time.Reset("finish");
            impl::FinishInterrupted(responder_);
        }
        // In Callback API, as soon as Finish completes, OnDone is called, and unary request & response are
        // destroyed. Reactor retains RawContext until processing, including post-finish hooks, is complete.

        scope_time.Reset("post_finish");

        if (finished) {
            UASSERT(status_.has_value());
            impl::ReportFinished(*status_, state_);
        } else {
            impl::ReportInterrupted(state_);
        }
    }

private:
    void DeserializeInitialRequest() {
        if constexpr (IsSingleRequestMethod(CallTraits::kRpcType)) {
            using Storage = MessageStorage<Request>;
            initial_request_storage_.emplace(state_.arena ? Storage::AllocateOnArena(*state_.arena) : Storage{});
            auto status = ugrpc::impl::DeserializeMessage(
                std::move(serialized_initial_request_),
                initial_request_storage_->Get()
            );
            if (!status.ok()) {
                status_ = std::move(status);
            }
        }
    }

    auto CallHandler() {
        Context context{utils::impl::InternalTag{}, state_};

        if constexpr (!IsSingleRequestMethod(CallTraits::kRpcType)) {
            return (service_.*service_method_)(context, responder_);
        } else if constexpr (CallTraits::kRpcType == RpcType::kUnary) {
            return (service_.*service_method_)(context, std::move(initial_request_storage_->Get()));
        } else if constexpr (CallTraits::kRpcType == RpcType::kServerStreaming) {
            return (service_.*service_method_)(context, std::move(initial_request_storage_->Get()), responder_);
        } else {
            static_assert(!sizeof(CallTraits), "Unexpected RpcType");
        }
    }

    CallState& state_;
    Responder responder_;
    // After processing, holds the final status for the client. std::nullopt means the call was interrupted.
    std::optional<grpc::Status> status_;
    // Initial request is the request which is sent to the service together with RPC initiation.
    // Unary-request RPCs have an initial request, client-streaming RPCs don't.
    SerializedInitialRequest& serialized_initial_request_;
    std::optional<MessageStorage<Request>> initial_request_storage_;
    ServiceBase& service_;
    const ServiceMethod service_method_;
};

}  // namespace ugrpc::server::impl

USERVER_NAMESPACE_END
