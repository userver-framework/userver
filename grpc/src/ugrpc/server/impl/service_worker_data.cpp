#include <userver/ugrpc/server/impl/service_worker_data.hpp>

#include <optional>
#include <utility>

#include <userver/utils/assert.hpp>

#include <userver/ugrpc/impl/statistics_storage.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::server::impl {

ServiceData::ServiceData(ServiceInternals&& internals, const ugrpc::impl::StaticServiceMetadata& metadata)
    : internals(std::move(internals)),
      metadata(metadata),
      service_statistics(this->internals.statistics_storage.GetServiceStatistics(metadata, std::nullopt))
{
    UASSERT(this->internals.use_callback_api == (this->internals.completion_queues == nullptr));
}

ServiceData::~ServiceData() { wait_tokens.WaitForAllTokens(); }

}  // namespace ugrpc::server::impl

USERVER_NAMESPACE_END
