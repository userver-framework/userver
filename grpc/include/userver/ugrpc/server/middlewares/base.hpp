#pragma once

/// @file userver/ugrpc/server/middlewares/base.hpp
/// @brief @copybrief ugrpc::server::MiddlewareBase

#include <cstddef>
#include <optional>
#include <string>

#include <google/protobuf/message.h>
#include <grpcpp/support/status.h>

#include <userver/components/component_base.hpp>
#include <userver/dynamic_config/snapshot.hpp>
#include <userver/middlewares/groups.hpp>
#include <userver/middlewares/runner.hpp>
#include <userver/utils/impl/internal_tag_fwd.hpp>
#include <userver/utils/optional_ref.hpp>

#include <userver/ugrpc/rpc_type.hpp>
#include <userver/ugrpc/server/call_context.hpp>
#include <userver/ugrpc/server/middlewares/fwd.hpp>

namespace google::protobuf {

class ServiceDescriptor;

}  // namespace google::protobuf

USERVER_NAMESPACE_BEGIN

namespace ugrpc::impl {

class RpcStatisticsScope;

}  // namespace ugrpc::impl

/// @see @ref scripts/docs/en/userver/grpc/server_middlewares.md
namespace ugrpc::server::middlewares {}

namespace ugrpc::server {

/// @ingroup userver_grpc_server_middlewares
///
/// @brief Service meta info for a middleware construction.
struct ServiceInfo final {
    /// Name of the service component for which the middlewares are being instantiated.
    std::string service_component_name;

    /// Full gRPC service name in the form `package.name.ServiceName`.
    ///
    /// For @ref ugrpc::server::GenericServiceBase "generic services", there is no name,
    /// and only one middleware instance is created for all RPCs.
    std::optional<std::string> full_service_name;

    /// Protobuf descriptor of the service.
    ///
    /// For @ref ugrpc::server::GenericServiceBase "generic services", there is no descriptor.
    ///
    /// If request and response messages are defined in a separate `.proto` file, then there might not be
    /// a `ServiceDescriptor` for a non-generic RPC,
    /// see [Protobuf issue](https://github.com/protocolbuffers/protobuf/issues/4221).
    const google::protobuf::ServiceDescriptor* service_descriptor{nullptr};
};

/// @ingroup userver_grpc_server_middlewares
///
/// @brief Context for middleware-specific data during gRPC call.
/// @details Can be used without a coroutine.
class MiddlewareCallContext final : public CallContextBase {
public:
    /// @cond
    // For internal use only
    MiddlewareCallContext(utils::impl::InternalTag, impl::CallState& state, std::optional<grpc::Status>& status);
    /// @endcond

    /// @brief Aborts the RPC, returning the specified status to the upstream client, see details below.
    ///
    /// It should be the last command in middlewares hooks.
    ///
    /// If that method is called in methods:
    ///
    /// 1. @ref ugrpc::server::MiddlewareBase::PreCallStart - remaining PreCallStart hooks and the handler task
    ///    won't run. Only previously successful PreCallStart hooks are paired with PostCallFinish.
    /// 2. @ref ugrpc::server::MiddlewareBase::OnCallStart - remaining OnCallStart hooks won't be called.
    ///    OnCallFinish hooks will be called for middlewares whose OnCallStart succeeded before `SetError`.
    ///    PostCallFinish hooks will be called for middlewares whose PreCallStart succeeded.
    /// 3. @ref ugrpc::server::MiddlewareBase::PostRecvMessage or @ref ugrpc::server::MiddlewareBase::PreSendMessage :
    ///    PostCallFinish hooks will be called for middlewares whose PreCallStart succeeded.
    ///    * unary: handler won't be called - all. All `OnCallFinish` hooks will be called.
    ///    * stream: from Read/Write throws a special exception, that ends a handler. All `OnCallFinish` hooks will be
    ///      called.
    /// 4. @ref ugrpc::server::MiddlewareBase::OnCallFinish and @ref ugrpc::server::MiddlewareBase::PostCallFinish -
    ///    have no effect on the final status or remaining hooks.
    ///
    /// Example usage
    ///
    /// @snippet samples/grpc_middleware_service/src/middlewares/server/auth.cpp Middleware implementation
    void SetError(grpc::Status&& status) noexcept;

    /// @returns RPC type
    RpcType GetRpcType() const noexcept;

    /// @brief Get the initial dynamic config snapshot.
    /// Available in @ref ugrpc::server::MiddlewareBase::PreCallStart and
    /// @ref ugrpc::server::MiddlewareBase::OnCallStart, and in the initial request's
    /// @ref ugrpc::server::MiddlewareBase::PostRecvMessage for unary and server-streaming RPCs.
    /// The snapshot is released before the handler runs; do not access it in completion hooks.
    const dynamic_config::Snapshot& GetInitialDynamicConfig() const;

    /// @brief Serialized size of the request message most recently received on this call.
    ///
    /// This is the size of the wire buffer, which is cheaper than calling
    /// `google::protobuf::Message::ByteSizeLong` on the parsed request.
    /// For a streaming RPC it is the latest message read so far, not a distinguished final request of the RPC:
    /// another request message may still arrive.
    ///
    /// While the call is running, only the read side may call this. On a bidirectional stream `PostRecvMessage`
    /// runs concurrently with the write side, and calling this from `PreSendMessage` or `PreSendStatus` is a data
    /// race. `OnCallFinish` runs after both sides have completed.
    std::optional<std::size_t> GetLatestRequestSizeBytes() const noexcept;

    /// @brief Serialized size of the response message most recently sent on this call.
    ///
    /// This is the size of the wire buffer, which is cheaper than calling
    /// `google::protobuf::Message::ByteSizeLong` on the response.
    /// For a streaming RPC it is the latest message sent so far, not a distinguished final response of the RPC:
    /// another response message may still be sent.
    ///
    /// The response is serialized after `PreSendMessage` and `PreSendStatus`, because those hooks may modify it or
    /// replace it with an error. In those hooks the size is empty for unary and client-streaming RPCs, and it is the
    /// previous message for a response stream. `OnCallFinish` runs after serialization; there it is empty if
    /// serializing the final response failed.
    ///
    /// While the call is running, only the write side may call this. On a bidirectional stream `PreSendMessage` runs
    /// concurrently with the read side, and calling this from `PostRecvMessage` is a data race. `OnCallFinish` runs
    /// after both sides have completed.
    std::optional<std::size_t> GetLatestResponseSizeBytes() const noexcept;

    /// @cond
    // For internal use only.
    ugrpc::impl::RpcStatisticsScope& GetStatistics(utils::impl::InternalTag);
    /// @endcond

    /// @brief Get the span of the current RPC, or std::nullopt if it has not been created at this stage.
    utils::OptionalRef<tracing::Span> GetOptionalSpan() noexcept;

    /// @brief Get the span of the current RPC.
    /// @warning Do not call this method from @ref ugrpc::server::MiddlewareBase::PreCallStart or
    /// @ref ugrpc::server::MiddlewareBase::PostCallFinish because the span may be absent.
    /// Use @ref ugrpc::server::MiddlewareCallContext::GetOptionalSpan in these hooks.
    tracing::Span& GetSpan();

private:
    std::optional<grpc::Status>& status_;
};

/// @ingroup userver_base_classes userver_grpc_server_middlewares
///
/// @brief Base class for server gRPC middleware
class MiddlewareBase {
public:
    MiddlewareBase();
    MiddlewareBase(const MiddlewareBase&) = delete;
    MiddlewareBase& operator=(const MiddlewareBase&) = delete;
    MiddlewareBase& operator=(MiddlewareBase&&) = delete;

    virtual ~MiddlewareBase();

    /// @brief Invoked in pipeline order before scheduling the handler task.
    /// @details Runs outside a coroutine. Must be fast, non-blocking and use no coroutine-specific APIs.
    /// Calling @ref ugrpc::server::MiddlewareCallContext::SetError or throwing stops acceptance and
    /// prevents the handler task from starting.
    virtual void PreCallStart(MiddlewareCallContext& context) const;

    /// @brief This hook is invoked once per Call (RPC), after the message metadata is received, but before the handler
    /// function is called.
    virtual void OnCallStart(MiddlewareCallContext& context) const;

    /// @brief The function is invoked after each received message.
    ///
    /// PostRecvMessage is called:
    ///  * unary: exactly once per Call (RPC)
    ///  * stream: 0, 1 or more times
    virtual void PostRecvMessage(MiddlewareCallContext& context, google::protobuf::Message& request) const;

    /// @brief The function is invoked before each sent message.
    ///
    /// PreSendMessage is called:
    ///  * unary: 0 or 1 per Call (RPC), depending on whether the RPC returns a response or a failed status
    ///  * stream: once per response message, that is, 0, 1, more times per Call (RPC).
    virtual void PreSendMessage(MiddlewareCallContext& context, google::protobuf::Message& response) const;

    /// @brief The function is invoked before sending the final status of the call.
    ///
    /// PreSendStatus is called exactly once per Call (RPC), right before sending
    /// the final gRPC status to the client. This allows middlewares to inspect
    /// and potentially modify the status that will be sent to the client.
    virtual void PreSendStatus(MiddlewareCallContext& context, grpc::Status& status) const;

    /// @brief This hook is invoked once per Call (RPC), after the handler function
    /// has finished execution and the final status is determined.
    ///
    /// OnCallFinish is called in reverse pipeline order only for middlewares whose OnCallStart succeeded.
    /// It runs before @ref ugrpc::server::MiddlewareBase::PostCallFinish.
    /// This is useful for cleanup operations, logging, or metrics collection that should
    /// happen after the RPC is completely processed.
    /// @param context The middleware call context containing call information
    /// @param status The final status, or std::nullopt if the RPC was interrupted.
    /// Its presence does not guarantee delivery to the client.
    virtual void OnCallFinish(MiddlewareCallContext& context, const std::optional<grpc::Status>& status) const;

    /// @brief Invoked once, in reverse pipeline order, for each successful
    /// @ref ugrpc::server::MiddlewareBase::PreCallStart, after call processing ends.
    /// @details May run outside a coroutine. Must be fast and non-blocking.
    /// Use @ref ugrpc::server::MiddlewareCallContext::GetOptionalSpan to access the span.
    /// @param context The call context. Data stored during PreCallStart remains available.
    /// @param status The final status, or std::nullopt if the RPC was interrupted.
    /// Its presence does not guarantee delivery to the client.
    virtual void PostCallFinish(MiddlewareCallContext& context, const std::optional<grpc::Status>& status) const;
};

/// @ingroup userver_base_classes
///
/// @brief Factory that creates specific server middlewares for services.
///
/// Override `CreateMiddleware` to create middleware for your gRPC service.
/// If you declare a static config for a middleware, you must override `GetMiddlewareConfigSchema`.
///
/// @note If you are not going to use a static config, ugrpc::server::ServiceInfo and your middleware is default
/// constructible, just use ugrpc::server::SimpleMiddlewareFactoryComponent.
///
/// ## Static options:
///
/// Options inherited from @ref middlewares::MiddlewareFactoryComponentBase :
/// @include{doc} scripts/docs/en/components_schema/core/src/middlewares/factory_component_base.md
///
/// Options inherited from @ref components::ComponentBase :
/// @include{doc} scripts/docs/en/components_schema/core/src/components/impl/component_base.md
///
/// ## Example:
///
/// @snippet samples/grpc_middleware_service/src/middlewares/server/meta_filter.hpp gRPC middleware sample
/// @snippet samples/grpc_middleware_service/src/middlewares/server/meta_filter.cpp gRPC middleware sample
///
/// And there is a possibility to override the middleware config per service:
///
/// @snippet samples/grpc_middleware_service/configs/static_config.yaml gRPC greeter-service sample

using MiddlewareFactoryComponentBase =
    USERVER_NAMESPACE::middlewares::MiddlewareFactoryComponentBase<MiddlewareBase, ServiceInfo>;

/// @ingroup userver_components
///
/// @brief The alias for a short-cut server middleware factory.
///
/// ## Static options:
///
/// Options inherited from @ref middlewares::MiddlewareFactoryComponentBase :
/// @include{doc} scripts/docs/en/components_schema/core/src/middlewares/factory_component_base.md
///
/// Options inherited from @ref components::ComponentBase :
/// @include{doc} scripts/docs/en/components_schema/core/src/components/impl/component_base.md
///
/// ## Example usage:
///
/// @snippet samples/grpc_middleware_service/src/middlewares/server/auth.hpp Middleware declaration
///
/// ## Static config example
///
/// @snippet samples/grpc_middleware_service/configs/static_config.yaml grpc-server-auth static config

template <typename Middleware>
using SimpleMiddlewareFactoryComponent =
    USERVER_NAMESPACE::middlewares::impl::SimpleMiddlewareFactoryComponent<MiddlewareBase, Middleware, ServiceInfo>;

}  // namespace ugrpc::server

USERVER_NAMESPACE_END
