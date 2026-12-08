#pragma once

#include <string_view>

#include <grpcpp/support/status.h>

#include <userver/tracing/span.hpp>

namespace grpc {
class ClientContext;
}  // namespace grpc

USERVER_NAMESPACE_BEGIN

namespace ugrpc::client::impl {

void AddTracingMetadata(grpc::ClientContext& client_context, const tracing::Span& span);

void SetStatusForSpan(tracing::Span& span, const grpc::Status& status) noexcept;

void SetErrorForSpan(tracing::Span& span, std::string_view error_message) noexcept;

}  // namespace ugrpc::client::impl

USERVER_NAMESPACE_END
