#pragma once

#include <grpcpp/server_context.h>

#include <userver/ugrpc/server/storage_context.hpp>
#include <userver/utils/any_storage.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::server::impl {

void AddRatelimitMetadata(grpc::ServerContextBase& server_context, utils::AnyStorage<StorageContext>& storage_context);

}  // namespace ugrpc::server::impl

USERVER_NAMESPACE_END
