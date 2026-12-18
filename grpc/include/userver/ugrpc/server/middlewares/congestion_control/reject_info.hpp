#pragma once

#include <string>

#include <userver/ugrpc/server/storage_context.hpp>
#include <userver/utils/any_storage.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::server::middlewares::congestion_control {

/// @brief Information about an RPC rejected by congestion control.
struct RejectInfo final {
    /// Identifies the limiter that rejected the RPC.
    std::string limiter;

    /// Explains why the RPC was rejected.
    std::string reason;
};

/// @brief A call storage tag populated when congestion control rejects the RPC.
inline const utils::AnyStorageDataTag<StorageContext, RejectInfo> kRejectInfoTag;

}  // namespace ugrpc::server::middlewares::congestion_control

USERVER_NAMESPACE_END
