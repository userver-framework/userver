#include <userver/ugrpc/server/middlewares/base.hpp>

#include <userver/components/component.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/impl/internal_tag.hpp>

#include <userver/ugrpc/rpc_type.hpp>
#include <userver/ugrpc/server/impl/call_state.hpp>
#include <userver/ugrpc/server/impl/exceptions.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::server {

MiddlewareCallContext::MiddlewareCallContext(
    utils::impl::InternalTag,
    impl::CallState& state,
    std::optional<grpc::Status>& status
)
    : CallContextBase(utils::impl::InternalTag{}, state),
      status_(status)
{}

void MiddlewareCallContext::SetError(grpc::Status&& status) noexcept {
    UASSERT(!status.ok());
    if (!status.ok()) {
        status_ = std::move(status);
    }
}

RpcType MiddlewareCallContext::GetRpcType() const noexcept { return GetCallState(utils::impl::InternalTag{}).rpc_type; }

const dynamic_config::Snapshot& MiddlewareCallContext::GetInitialDynamicConfig() const {
    const auto& config_snapshot = GetCallState(utils::impl::InternalTag{}).config_snapshot;
    UINVARIANT(
        config_snapshot.has_value(),
        "The dynamic config snapshot may have been accessed from a middleware hook invoked after handler execution"
    );
    return *config_snapshot;
}

ugrpc::impl::RpcStatisticsScope& MiddlewareCallContext::GetStatistics(utils::impl::InternalTag) {
    return GetCallState(utils::impl::InternalTag{}).statistics_scope;
}

std::optional<std::size_t> MiddlewareCallContext::GetLatestRequestSizeBytes() const noexcept {
    return GetCallState(utils::impl::InternalTag{}).latest_request_size_bytes;
}

std::optional<std::size_t> MiddlewareCallContext::GetLatestResponseSizeBytes() const noexcept {
    return GetCallState(utils::impl::InternalTag{}).latest_response_size_bytes;
}

utils::OptionalRef<tracing::Span> MiddlewareCallContext::GetOptionalSpan() noexcept {
    auto& state = GetCallState(utils::impl::InternalTag{});
    return state.HasSpan() ? utils::OptionalRef{state.GetSpan()} : std::nullopt;
}

tracing::Span& MiddlewareCallContext::GetSpan() {
    auto& state = GetCallState(utils::impl::InternalTag{});
    UINVARIANT(state.HasSpan(), "The RPC span has not been initialized");
    return state.GetSpan();
}

MiddlewareBase::MiddlewareBase() = default;

MiddlewareBase::~MiddlewareBase() = default;

void MiddlewareBase::PreCallStart(MiddlewareCallContext&) const {}

void MiddlewareBase::OnCallStart(MiddlewareCallContext&) const {}

void MiddlewareBase::PostRecvMessage(MiddlewareCallContext&, google::protobuf::Message&) const {}

void MiddlewareBase::PreSendMessage(MiddlewareCallContext&, google::protobuf::Message&) const {}

void MiddlewareBase::PreSendStatus(MiddlewareCallContext&, grpc::Status&) const {}

void MiddlewareBase::OnCallFinish(MiddlewareCallContext&, const std::optional<grpc::Status>&) const {}

void MiddlewareBase::PostCallFinish(MiddlewareCallContext&, const std::optional<grpc::Status>&) const {}

}  // namespace ugrpc::server

USERVER_NAMESPACE_END
