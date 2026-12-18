#pragma once

#include <array>
#include <cstddef>
#include <functional>
#include <memory>
#include <type_traits>
#include <utility>

#include <grpcpp/completion_queue.h>
#include <grpcpp/impl/service_type.h>
#include <grpcpp/support/byte_buffer.h>
#include <grpcpp/support/server_callback.h>
#include <grpcpp/support/status.h>
#include <boost/smart_ptr/intrusive_ref_counter.hpp>

#include <userver/engine/task/current_task.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/impl/wait_token_storage.hpp>
#include <userver/utils/make_intrusive_ptr.hpp>

#include <userver/ugrpc/impl/async_service.hpp>
#include <userver/ugrpc/impl/event_base.hpp>
#include <userver/ugrpc/impl/static_service_metadata.hpp>
#include <userver/ugrpc/rpc_type.hpp>
#include <userver/ugrpc/server/impl/async_call_processor.hpp>
#include <userver/ugrpc/server/impl/call_traits.hpp>
#include <userver/ugrpc/server/impl/callback_responder.hpp>
#include <userver/ugrpc/server/impl/completion_queue_pool.hpp>
#include <userver/ugrpc/server/impl/context_allocator.hpp>
#include <userver/ugrpc/server/impl/request_async_call.hpp>
#include <userver/ugrpc/server/impl/service_internals.hpp>
#include <userver/ugrpc/server/impl/service_worker.hpp>
#include <userver/ugrpc/server/impl/service_worker_data.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::server::impl {

template <typename CallTraits, typename AsyncService>
void RequestAsyncCall(
    AsyncService& async_service,
    int method_id,
    typename CallTraits::RawContext& server_context,
    typename CallTraits::SerializedInitialRequest& serialized_initial_request,
    typename CallTraits::RawResponder& stream,
    grpc::ServerCompletionQueue& cq,
    void* tag
) {
    if constexpr (!std::is_same_v<ugrpc::impl::AsyncGenericService, AsyncService>) {
        if constexpr (ugrpc::IsSingleRequestMethod(CallTraits::kRpcType)) {
            impl::RequestAsyncCall(
                async_service,
                method_id,
                &server_context,
                &serialized_initial_request,
                &stream,
                &cq,
                &cq,
                tag
            );
        } else {
            impl::RequestAsyncCall(async_service, method_id, &server_context, &stream, &cq, &cq, tag);
        }
    } else {
        impl::RequestAsyncCall(async_service, &server_context, &stream, &cq, &cq, tag);
    }
}

template <typename CallTraits>
void FinishWithError(typename CallTraits::RawResponder& responder, const grpc::Status& status, void* tag) {
    if constexpr (ugrpc::IsSingleResponseMethod(CallTraits::kRpcType)) {
        responder.FinishWithError(status, tag);
    } else {
        responder.Finish(status, tag);
    }
}

template <typename GrpcppService, typename CallTraits>
class CallData final : public boost::intrusive_ref_counter<CallData<GrpcppService, CallTraits>> {
public:
    using AsyncService = ugrpc::impl::AsyncService<GrpcppService>;

    static void AcceptCall(
        AsyncService& async_service,
        const MethodData<CallTraits>& method_data,
        std::size_t queue_id
    ) {
        auto calld = utils::make_intrusive_ptr<CallData>(async_service, method_data, queue_id);

        // Based on the tensorflow code, we must first call AsyncNotifyWhenDone
        // and only then RequestCall<>
        // see
        // https://git.ecdf.ed.ac.uk/s1886313/tensorflow/-/blob/438604fc885208ee05f9eef2d0f2c630e1360a83/tensorflow/core/distributed_runtime/rpc/grpc_call.h#L201
        // and grpc::ServerContext::AsyncNotifyWhenDone
        calld->server_context_.AsyncNotifyWhenDone(calld->on_done_.GetCompletionTag());

        calld->RequestAsyncCall();
    }

    CallData(AsyncService& async_service, const MethodData<CallTraits>& method_data, std::size_t queue_id)
        : wait_token_(method_data.service_data.wait_tokens.GetToken()),
          async_service_(async_service),
          method_data_(method_data),
          queue_id_(queue_id)
    {}

    void OnAccept(bool ok) noexcept {
        if (!ok) {
            // the CompletionQueue is shutting down

            // Do not wait for notify_when_done. When queue is shutting down, it will
            // not be called.
            // https://github.com/grpc/grpc/issues/10136
            on_done_.Release();
            return;
        }

        // request for another call immediately, as advised by gRPC docs
        CallData::AcceptCall(async_service_, method_data_, queue_id_);

        UASSERT(!engine::current_task::IsTaskProcessorThread());
        async_call_processor_.ProcessAsync(*this);
    }

    void OnDone() noexcept {
        if (server_context_.IsCancelled()) {
            async_call_processor_.RequestCancel();
        }
    }

    void FinishWithError(grpc::Status status) {
        impl::FinishWithError<CallTraits>(responder_, status, on_finish_.GetCompletionTag());
    }

private:
    using ServerContext = typename CallTraits::RawContext;
    using SerializedInitialRequest = typename CallTraits::SerializedInitialRequest;
    using Responder = typename CallTraits::RawResponder;

    class Event final : public ugrpc::impl::EventBase {
    public:
        enum class EventType { kAccept, kFinish, kDone };

        Event(CallData& calld, EventType event_type)
            : calld_{calld},
              event_type_{event_type}
        {}

        void* GetCompletionTag() noexcept {
            // Ref for CompletionQueue; released in `Notify`.
            intrusive_ptr_add_ref(&calld_);

            return static_cast<EventBase*>(this);
        }

        void Notify(bool ok) noexcept override {
            switch (event_type_) {
                case EventType::kAccept:
                    calld_.OnAccept(ok);
                    break;
                case EventType::kFinish:
                    // No special handling needed apart from Release below.
                    break;
                case EventType::kDone:
                    // Server-side AsyncNotifyWhenDone: ok should always be true
                    UASSERT(ok);
                    calld_.OnDone();
                    break;
            }

            Release();
        }

        void Release() noexcept { intrusive_ptr_release(&calld_); }

    private:
        CallData& calld_;
        EventType event_type_{};
    };

    void RequestAsyncCall() {
        auto& cq = method_data_.service_data.internals.completion_queues->GetQueue(queue_id_);

        impl::RequestAsyncCall<CallTraits>(
            async_service_,
            method_data_.method_id,
            server_context_,
            serialized_initial_request_,
            responder_,
            cq,
            on_accept_.GetCompletionTag()
        );
    }

    // 'wait_token_' must be the first field, because its lifetime keeps
    // ServiceData alive during server shutdown.
    const utils::impl::WaitTokenStorageLock wait_token_;

    AsyncService& async_service_;
    const MethodData<CallTraits> method_data_;
    const std::size_t queue_id_;

    ServerContext server_context_;
    SerializedInitialRequest serialized_initial_request_{};
    Responder responder_{&server_context_};

    AsyncCallProcessor<CallTraits>
        async_call_processor_{method_data_, server_context_, serialized_initial_request_, responder_};

    Event on_accept_{*this, Event::EventType::kAccept};
    Event on_finish_{*this, Event::EventType::kFinish};
    Event on_done_{*this, Event::EventType::kDone};
};

template <typename CallbackTraits>
// NOLINTNEXTLINE(fuchsia-multiple-inheritance)
class Reactor final : public boost::intrusive_ref_counter<Reactor<CallbackTraits>>, public CallbackTraits::ReactorBase {
    using ServerContext = typename CallbackTraits::RawContext;
    using SerializedInitialRequest = typename CallbackTraits::SerializedInitialRequest;
    using SerializedFinalResponse = typename CallbackTraits::SerializedFinalResponse;

public:
    using CallbackTraits::ReactorBase::Finish;

    Reactor(
        const MethodData<CallbackTraits>& method_data,
        ServerContext& server_context,
        const SerializedInitialRequest& serialized_initial_request,
        SerializedFinalResponse& serialized_final_response
    )
        : wait_token_{method_data.service_data.wait_tokens.GetToken()},
          method_data_{method_data},
          server_context_{impl::ContextAddRef(server_context)},
          callback_responder_{*this, *server_context_, serialized_final_response},
          async_call_processor_{
              method_data_,
              *server_context_,
              // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
              const_cast<SerializedInitialRequest&>(serialized_initial_request),
              callback_responder_
          }
    {
        intrusive_ptr_add_ref(this);

        if constexpr (!std::is_same_v<SerializedInitialRequest, NoSerializedInitialRequest>) {
            // The Callback API may accept a call without an initial request message.
            if (!serialized_initial_request.Valid()) [[unlikely]] {
                FinishWithError(grpc::Status{grpc::StatusCode::INTERNAL, "No valid request byte buffer"});
                return;
            }
        }

        async_call_processor_.ProcessAsync(*this);
    }

    // NOLINTNEXTLINE(modernize-use-override,cppcoreguidelines-explicit-virtual-functions,hicpp-use-override)
    virtual void OnCancel() { async_call_processor_.RequestCancel(); }

    // NOLINTNEXTLINE(modernize-use-override,cppcoreguidelines-explicit-virtual-functions,hicpp-use-override)
    virtual void OnDone() { intrusive_ptr_release(this); }

    // NOLINTNEXTLINE(modernize-use-override,cppcoreguidelines-explicit-virtual-functions,hicpp-use-override)
    virtual bool InternalInlineable() { return true; }

    // NOLINTNEXTLINE(modernize-use-override,cppcoreguidelines-explicit-virtual-functions,hicpp-use-override)
    void OnReadDone(bool ok) { callback_responder_.NotifyRead(ok); }

    // NOLINTNEXTLINE(modernize-use-override,cppcoreguidelines-explicit-virtual-functions,hicpp-use-override)
    void OnWriteDone(bool ok) { callback_responder_.NotifyWrite(ok); }

    void FinishWithError(grpc::Status status) {
        UASSERT(!status.ok());
        Finish(status);
    }

private:
    const utils::impl::WaitTokenStorageLock wait_token_;
    const MethodData<CallbackTraits> method_data_;

    // Keep the context alive for OnCallFinish hooks after gRPC's OnDone.
    const ContextIntrusiveRef<ServerContext> server_context_;

    CallbackResponder<CallbackTraits> callback_responder_;
    AsyncCallProcessor<CallbackTraits> async_call_processor_;
};

template <typename CallbackTraits>
class ReactorGetter final {
public:
    explicit ReactorGetter(const MethodData<CallbackTraits>& method_data)
        : method_data_{method_data}
    {}

    grpc::ServerUnaryReactor* operator()(
        typename CallbackTraits::RawContext* server_context,
        const typename CallbackTraits::SerializedInitialRequest* request,
        typename CallbackTraits::SerializedFinalResponse* response
    ) const
    requires(CallbackTraits::kRpcType == RpcType::kUnary)
    {
        UASSERT(server_context);
        UASSERT(request);
        UASSERT(response);
        return new Reactor{method_data_, *server_context, *request, *response};
    }

    grpc::ServerWriteReactor<grpc::ByteBuffer>* operator()(
        typename CallbackTraits::RawContext* server_context,
        const typename CallbackTraits::SerializedInitialRequest* request
    ) const
    requires(CallbackTraits::kRpcType == RpcType::kServerStreaming)
    {
        UASSERT(server_context);
        UASSERT(request);
        return new Reactor{method_data_, *server_context, *request, no_final_response};
    }

    grpc::ServerReadReactor<grpc::ByteBuffer>* operator()(
        typename CallbackTraits::RawContext* server_context,
        typename CallbackTraits::SerializedFinalResponse* response
    ) const
    requires(CallbackTraits::kRpcType == RpcType::kClientStreaming)
    {
        UASSERT(server_context);
        UASSERT(response);
        return new Reactor{method_data_, *server_context, no_serialized_initial_request, *response};
    }

    grpc::ServerBidiReactor<grpc::ByteBuffer, grpc::ByteBuffer>* operator()(
        typename CallbackTraits::RawContext* server_context
    ) const
    requires(CallbackTraits::kRpcType == RpcType::kBidiStreaming)
    {
        return new Reactor{method_data_, *server_context, no_serialized_initial_request, no_final_response};
    }

private:
    const MethodData<CallbackTraits> method_data_;
};

template <typename GrpcppService, typename Service, typename... ServiceMethods>
void StartProcessing(
    ugrpc::impl::AsyncService<GrpcppService>& async_service,
    ServiceData& service_data,
    Service& service,
    ServiceMethods... service_methods
) {
    UASSERT(service_data.internals.completion_queues);
    for (std::size_t queue_id = 0; queue_id < service_data.internals.completion_queues->GetSize(); ++queue_id) {
        std::size_t method_id = 0;
        (CallData<GrpcppService, CallTraits<ServiceMethods>>::AcceptCall(
             async_service,
             {service_data, method_id++, service, service_methods},
             queue_id
         ),
         ...);
    }
}

template <typename ServiceMethod, typename GrpcppService>
void SetupCallback(
    ugrpc::impl::AsyncService<GrpcppService>& async_service,
    const MethodData<CallbackCallTraits<CallTraits<ServiceMethod>>>& method_data
) {
    using CallbackTraits = CallbackCallTraits<CallTraits<ServiceMethod>>;

    async_service.MarkMethodCallback(
        method_data.method_id,
        new typename CallbackTraits::CallbackMethodHandler(ReactorGetter<CallbackTraits>{method_data})
    );
}

template <typename GrpcppService, typename Service, typename... ServiceMethods>
void SetupCallbacks(
    ugrpc::impl::AsyncService<GrpcppService>& async_service,
    ServiceData& service_data,
    Service& service,
    ServiceMethods... service_methods
) {
    std::size_t method_id = 0;
    (impl::SetupCallback<ServiceMethods>(async_service, {service_data, method_id++, service, service_methods}), ...);
}

template <typename GrpcppService>
class ServiceWorkerImpl final : public ServiceWorker {
public:
    template <typename Service, typename... ServiceMethods>
    ServiceWorkerImpl(
        ServiceInternals&& internals,
        ugrpc::impl::StaticServiceMetadata&& metadata,
        Service& service,
        ServiceMethods... service_methods
    )
        : service_data_(std::move(internals), std::move(metadata))
    {
        if (service_data_.internals.use_callback_api) {
            impl::SetupCallbacks(async_service_, service_data_, service, service_methods...);
        } else {
            start_ = [this, &service, service_methods...] {
                impl::StartProcessing(async_service_, service_data_, service, service_methods...);
            };
        }
    }

    grpc::Service& GetService() override { return async_service_; }

    const ugrpc::impl::StaticServiceMetadata& GetMetadata() const override { return service_data_.metadata; }

    void Start() override { start_(); }

private:
    // ServiceData waits for all calls before the async service is destroyed.
    ugrpc::impl::AsyncService<GrpcppService> async_service_;
    ServiceData service_data_;
    std::function<void()> start_;
};

// Called from 'MakeWorker' of code-generated service base classes
template <typename GrpcppService, typename Service, typename... ServiceMethods>
std::unique_ptr<ServiceWorker> MakeServiceWorker(
    ServiceInternals&& internals,
    const std::array<ugrpc::impl::MethodDescriptor, sizeof...(ServiceMethods)>& methods,
    Service& service,
    ServiceMethods... service_methods
) {
    return std::make_unique<ServiceWorkerImpl<GrpcppService>>(
        std::move(internals),
        ugrpc::impl::MakeStaticServiceMetadata<GrpcppService>(methods),
        service,
        service_methods...
    );
}

}  // namespace ugrpc::server::impl

USERVER_NAMESPACE_END
