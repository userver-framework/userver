#pragma once

#include <atomic>
#include <chrono>
#include <exception>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>

#include <grpcpp/support/status.h>

#include <userver/engine/async.hpp>
#include <userver/engine/impl/detach.hpp>
#include <userver/engine/impl/handoff_scope.hpp>
#include <userver/engine/task/cancel.hpp>
#include <userver/logging/log.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/fast_scope_guard.hpp>
#include <userver/utils/impl/internal_tag.hpp>

#include <userver/ugrpc/impl/static_service_metadata.hpp>
#include <userver/ugrpc/rpc_type.hpp>
#include <userver/ugrpc/server/call_context.hpp>
#include <userver/ugrpc/server/impl/call_hooks.hpp>
#include <userver/ugrpc/server/impl/call_processor.hpp>
#include <userver/ugrpc/server/impl/call_state.hpp>
#include <userver/ugrpc/server/impl/ratelimit_metadata.hpp>
#include <userver/ugrpc/server/impl/service_worker_data.hpp>
#include <userver/ugrpc/server/impl/status_utils.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::server::impl {

constexpr grpc::StatusCode kRatelimitedStatusCode{grpc::StatusCode::RESOURCE_EXHAUSTED};

template <typename CallTraits>
class AsyncCallProcessor final {
public:
    using ServerContext = typename CallTraits::RawContext;
    using SerializedInitialRequest = typename CallTraits::SerializedInitialRequest;
    using Responder = typename CallTraits::RawResponder;

    AsyncCallProcessor(
        const MethodData<CallTraits>& method_data,
        ServerContext& server_context,
        SerializedInitialRequest& serialized_initial_request,
        Responder& responder
    )
        : method_data_{method_data},
          server_context_{server_context},
          serialized_initial_request_{serialized_initial_request},
          responder_{responder}
    {}

    template <typename Call>
    void ProcessAsync(Call& call) noexcept {
        UASSERT(!state_ && !hooks_);

        try {
            intrusive_ptr_add_ref(&call);
            utils::FastScopeGuard cleanup_guard([this, &call]() noexcept {
                hooks_.reset();
                state_.reset();
                intrusive_ptr_release(&call);
            });
            utils::FastScopeGuard early_finish_guard([this, &call]() noexcept { FinishEarly(call); });

            state_.emplace(MakeCallParams(std::chrono::steady_clock::now()));
            hooks_.emplace(*state_);

            if constexpr (ugrpc::IsSingleRequestMethod(CallTraits::kRpcType)) {
                UASSERT(serialized_initial_request_.Valid());
                state_->latest_request_size_bytes = serialized_initial_request_.Length();
            }
            hooks_->RunPreCallStart(early_finish_status_);

            if (early_finish_status_) {
                return;
            }

            // The EventEngine callback returns soon, so its worker can run the handler next.
            const engine::impl::HandoffScope handoff_scope;
            auto process_call_task = engine::AsyncNoTracing(
                method_data_.service_data.internals.task_processor,
                // P3847R1 (DR) guarantees reverse destruction order for explicit captures.
                // FinishEarly must run before cleanup even if the task never starts.
                [this,
                 cleanup_guard = std::move(cleanup_guard),
                 early_finish_guard = std::move(early_finish_guard)]() mutable {
                    PrepareCallStateForTask();
                    if (early_finish_status_) {
                        return;
                    }

                    early_finish_guard.Release();
                    SetCancellationToken(engine::current_task::GetCancellationToken());
                    ProcessCall();
                }
            );

            engine::impl::DetachUnscopedUnsafeNoCancellationOnShutdown(
                utils::impl::InternalTag{},
                std::move(process_call_task)
            );
        } catch (const std::exception& ex) {
            LOG_ERROR() << "Failed to prepare or start a gRPC handler task: " << ex;
        }
    }

    void RequestCancel() {
        const auto token_registered = cancellation_flag_.exchange(true, std::memory_order_acq_rel);
        if (token_registered) {
            // cancel task if token is registered
            cancellation_token_.RequestCancel();
        }
    }

private:
    CallParams MakeCallParams(std::chrono::steady_clock::time_point call_accept_time) const {
        const auto& metadata = method_data_.service_data.metadata;
        std::string_view call_name = ugrpc::impl::GetMethodFullNameWithoutSlash(metadata, method_data_.method_id);
        std::string_view service_name = metadata.service_full_name;
        std::string_view method_name = ugrpc::impl::GetMethodName(metadata, method_data_.method_id);
        if constexpr (std::is_same_v<typename CallTraits::Context, GenericCallContext>) {
            const auto method_name_parts = ugrpc::impl::ParseMethodName(server_context_.method());
            call_name = method_name_parts.call_name;
            service_name = method_name_parts.service_name;
            method_name = method_name_parts.method_name;
        }

        return CallParams{
            server_context_,
            CallTraits::kRpcType,
            call_name,
            service_name,
            method_name,
            method_data_.method_statistics,
            method_data_.service_data.internals.statistics_storage,
            method_data_.service_data.internals.middlewares,
            method_data_.service_data.internals.config_source,
            method_data_.service_data.internals.tracing_config,
            method_data_.service_data.internals.use_protobuf_arena &&
                !std::is_same_v<typename CallTraits::Context, GenericCallContext>,
            call_accept_time,
        };
    }

    void PrepareCallStateForTask() {
        UASSERT(state_);
        UASSERT(!state_->HasSpan());

        try {
            state_->CreateSpan();
        } catch (const std::exception&) {
            early_finish_status_ = grpc::Status{grpc::StatusCode::INTERNAL, "Failed to prepare call state"};
        }
    }

    void ProcessCall() {
        UASSERT(state_ && hooks_);
        CallProcessor<CallTraits> call_processor{
            *state_,
            responder_,
            serialized_initial_request_,
            method_data_.service,
            method_data_.service_method,
        };

        call_processor.ProcessCall(*hooks_);
    }

    template <typename Call>
    void FinishEarly(Call& call) {
        if (!state_) {
            call.FinishWithError(grpc::Status{grpc::StatusCode::INTERNAL, "Failed to initialize call data"});
            return;
        }

        UASSERT(hooks_);
        auto& state = *state_;
        if (!early_finish_status_) {
            // All 'PreCallStart' were successful but we still need to finish call - this occurs
            // only when congestion control denied the call
            impl::AddRatelimitMetadata(server_context_, state.storage_context);
            early_finish_status_ = grpc::Status{kRatelimitedStatusCode, "Congestion control: rate limit exceeded"};
        }
        impl::NormalizeStatus(*early_finish_status_);
        call.FinishWithError(*early_finish_status_);
        state.statistics_scope.OnExplicitFinish(early_finish_status_->error_code());

        hooks_->RunPostCallFinish(early_finish_status_);
    }

    void SetCancellationToken(engine::TaskCancellationToken cancellation_token) {
        cancellation_token_ = std::move(cancellation_token);

        const auto rpc_cancelled = cancellation_flag_.exchange(true, std::memory_order_acq_rel);
        if (rpc_cancelled) {
            // Cancellation was requested before the handler registered its cancellation token.
            cancellation_token_.RequestCancel();
        }
    }

    const MethodData<CallTraits>& method_data_;

    ServerContext& server_context_;
    SerializedInitialRequest& serialized_initial_request_;
    Responder& responder_;
    std::optional<CallState> state_;
    std::optional<CallHooks> hooks_;
    std::optional<grpc::Status> early_finish_status_;
    engine::TaskCancellationToken cancellation_token_;

    // True if CancellationToken registered
    // or RPC IsCancelled.
    std::atomic<bool> cancellation_flag_{false};
};

}  // namespace ugrpc::server::impl

USERVER_NAMESPACE_END
