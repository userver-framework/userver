#pragma once

#include <cstddef>

#include <userver/utils/impl/wait_token_storage.hpp>

#include <userver/ugrpc/impl/static_service_metadata.hpp>
#include <userver/ugrpc/impl/statistics.hpp>
#include <userver/ugrpc/server/impl/service_internals.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::server::impl {

/// Per-gRPC-service data
struct ServiceData final {
    ServiceData(ServiceInternals&& internals, const ugrpc::impl::StaticServiceMetadata& metadata);

    ~ServiceData();

    const ServiceInternals internals;
    const ugrpc::impl::StaticServiceMetadata metadata;
    utils::impl::WaitTokenStorage wait_tokens;
    ugrpc::impl::ServiceStatistics& service_statistics;
};

/// Per-gRPC-method data
template <typename CallTraits>
struct MethodData final {
    ServiceData& service_data;
    const std::size_t method_id{};
    typename CallTraits::ServiceBase& service;
    const typename CallTraits::ServiceMethod service_method;
    ugrpc::impl::MethodStatistics& method_statistics{service_data.service_statistics.GetMethodStatistics(method_id)};
};

}  // namespace ugrpc::server::impl

USERVER_NAMESPACE_END
