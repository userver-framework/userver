#pragma once

#include <string>
#include <string_view>

#include <grpcpp/impl/codegen/config.h>

#include <userver/utils/expected.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::impl {

extern const grpc::string kXPrevAttempts;

extern const grpc::string kXYaTraceId;
extern const grpc::string kXYaSpanId;
extern const grpc::string kXYaRequestId;

extern const grpc::string kXBaggage;

extern const grpc::string kTraceParent;
extern const grpc::string kTraceState;

extern const grpc::string kXYaTaxiRatelimitedBy;
extern const grpc::string kXYaTaxiRatelimitReason;

extern const grpc::string kHostname;

extern const grpc::string kCongestionControlRatelimitReason;

extern const grpc::string kXOrigin;

extern const grpc::string kXTestsuiteErrorCode;
extern const grpc::string kXTestsuiteClientName;

extern const grpc::string kTestsuiteNetworkCode;
extern const grpc::string kTestsuiteTimeoutCode;

extern const grpc::string kXRequestDeadline;

utils::expected<void, std::string> ValidateMetadata(std::string_view meta_key, std::string_view meta_value);

}  // namespace ugrpc::impl

USERVER_NAMESPACE_END
