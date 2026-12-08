#include <ugrpc/impl/rpc_metadata.hpp>

#include <algorithm>

#include <fmt/format.h>

#include <userver/hostinfo/blocking/get_hostname.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::impl {

const grpc::string kXPrevAttempts = "x-prev-attempts";

const grpc::string kXYaTraceId = "x-yatraceid";
const grpc::string kXYaSpanId = "x-yaspanid";
const grpc::string kXYaRequestId = "x-yarequestid";

const grpc::string kXBaggage = "baggage";

const grpc::string kTraceParent = "traceparent";
const grpc::string kTraceState = "tracestate";

const grpc::string kXYaTaxiRatelimitedBy = "x-yataxi-ratelimited-by";
const grpc::string kXYaTaxiRatelimitReason = "x-yataxi-ratelimit-reason";

const grpc::string kHostname = hostinfo::blocking::GetRealHostName();

const grpc::string kCongestionControlRatelimitReason = "congestion-control";

const grpc::string kXOrigin = "x-origin";

const grpc::string kXTestsuiteErrorCode = "x-testsuite-error-code";
const grpc::string kXTestsuiteClientName = "x-testsuite-client-name";

const grpc::string kTestsuiteNetworkCode = "network";
const grpc::string kTestsuiteTimeoutCode = "timeout";

const grpc::string kXRequestDeadline = "x-request-deadline";

namespace {

/*
 *  Custom-Metadata -> Binary-Header / ASCII-Header
 *  Binary-Header -> {Header-Name "-bin" } {binary value}
 *  ASCII-Header -> Header-Name ASCII-Value
 *  Header-Name -> 1*( %x30-39 / %x61-7A / "_" / "-" / ".") ; 0-9 a-z _ - .
 *  ASCII-Value -> 1*( %x20-%x7E ) ; space and printable ASCII
 */

bool IsValidMetadataHeaderNameSymbol(char ch) {
    return ('0' <= ch && ch <= '9') || ('a' <= ch && ch <= 'z') || '_' == ch || '-' == ch || '.' == ch;
}

bool IsValidMetadataAsciiValueSymbol(char ch) { return '\x20' <= ch && ch <= '\x7E'; }

}  // namespace

utils::expected<void, std::string> ValidateMetadata(std::string_view meta_key, std::string_view meta_value) {
    if (!std::ranges::all_of(meta_key, IsValidMetadataHeaderNameSymbol)) {
        return utils::unexpected(fmt::format("Invalid metadata key '{}'", meta_key));
    }
    if (!meta_key.ends_with("-bin") && !std::ranges::all_of(meta_value, IsValidMetadataAsciiValueSymbol)) {
        return utils::unexpected(fmt::format("Invalid metadata value for key '{}'", meta_key));
    }
    return {};
}

}  // namespace ugrpc::impl

USERVER_NAMESPACE_END
