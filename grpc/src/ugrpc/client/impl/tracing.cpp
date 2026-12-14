#include <ugrpc/client/impl/tracing.hpp>

#include <string_view>
#include <vector>

#include <fmt/format.h>
#include <grpcpp/client_context.h>

#include <userver/logging/log.hpp>
#include <userver/tracing/manager.hpp>
#include <userver/tracing/opentelemetry.hpp>
#include <userver/tracing/tags.hpp>

#include <userver/ugrpc/impl/to_string.hpp>
#include <userver/ugrpc/status_codes.hpp>

#include <ugrpc/impl/rpc_metadata.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::client::impl {

void AddTracingMetadata(grpc::ClientContext& client_context, const tracing::Span& span) {
    std::vector<std::string_view> skipped_headers;
    const auto add_header = [&](const grpc::string& key, std::string_view value) {
        if (ugrpc::impl::ValidateMetadata(key, value).has_value()) {
            client_context.AddMetadata(key, ugrpc::impl::ToGrpcString(value));
        } else {
            skipped_headers.push_back(key);
        }
    };

    const auto span_id = span.GetSpanIdForPropagation();
    add_header(ugrpc::impl::kXYaTraceId, span.GetTraceId());
    add_header(ugrpc::impl::kXYaSpanId, span_id);
    add_header(ugrpc::impl::kXYaRequestId, span.GetLink());

    const auto flags_hex = fmt::format("{:02x}", static_cast<unsigned>(tracing::GetInheritedOtelTraceFlags()));
    const auto traceparent = tracing::opentelemetry::BuildTraceParentHeader(span.GetTraceId(), span_id, flags_hex);

    const auto tracestate = tracing::GetInheritedOtelTraceState();
    if (traceparent.has_value()) {
        add_header(ugrpc::impl::kTraceParent, traceparent.value());
        if (!tracestate.empty()) {
            add_header(ugrpc::impl::kTraceState, tracestate);
        }
    } else {
        skipped_headers.push_back(ugrpc::impl::kTraceParent);
        if (!tracestate.empty()) {
            skipped_headers.push_back(ugrpc::impl::kTraceState);
        }
    }

    if (!skipped_headers.empty()) {
        LOG_WARNING() << "Skipping tracing headers: " << skipped_headers;
    }
}

void SetStatusForSpan(tracing::Span& span, const grpc::Status& status) noexcept {
    try {
        span.AddTag(tracing::kGrpcCode, std::string(ugrpc::ToStringView(status.error_code())));
        if (!status.ok()) {
            SetErrorForSpan(span, status.error_message());
        }
    } catch (const std::exception& ex) {
        LOG_LIMITED_ERROR() << "Can not set status for span: " << ex;
    }
}

void SetErrorForSpan(tracing::Span& span, std::string_view error_message) noexcept {
    try {
        span.SetLogLevel(logging::Level::kWarning);
        span.AddTag(tracing::kErrorFlag, true);
        span.AddTag(tracing::kErrorMessage, std::string{error_message});
    } catch (const std::exception& ex) {
        LOG_LIMITED_ERROR() << "Can not set error for span: " << ex;
    }
}

}  // namespace ugrpc::client::impl

USERVER_NAMESPACE_END
