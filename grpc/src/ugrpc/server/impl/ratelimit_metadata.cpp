#include <userver/ugrpc/server/impl/ratelimit_metadata.hpp>

#include <userver/ugrpc/impl/to_string.hpp>
#include <userver/ugrpc/server/middlewares/congestion_control/reject_info.hpp>

#include <ugrpc/impl/rpc_metadata.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::server::impl {

void AddRatelimitMetadata(grpc::ServerContextBase& server_context, utils::AnyStorage<StorageContext>& storage_context) {
    storage_context.Set(
        middlewares::congestion_control::kRejectInfoTag,
        {
            .limiter = ugrpc::impl::ToString(ugrpc::impl::kHostname),
            .reason = ugrpc::impl::ToString(ugrpc::impl::kCongestionControlRatelimitReason),
        }
    );

    server_context.AddTrailingMetadata(ugrpc::impl::kXYaTaxiRatelimitedBy, ugrpc::impl::kHostname);
    server_context
        .AddTrailingMetadata(ugrpc::impl::kXYaTaxiRatelimitReason, ugrpc::impl::kCongestionControlRatelimitReason);
}

}  // namespace ugrpc::server::impl

USERVER_NAMESPACE_END
