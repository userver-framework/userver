#include <userver/ugrpc/client/middlewares/baggage/middleware.hpp>

#include <userver/baggage/baggage_manager.hpp>
#include <userver/logging/log.hpp>

#include <ugrpc/impl/rpc_metadata.hpp>
#include <userver/ugrpc/impl/to_string.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::client::middlewares::baggage {

void Middleware::PreStartCall(MiddlewareCallContext& context) const {
    const auto* bg = USERVER_NAMESPACE::baggage::BaggageManager::TryGetBaggage();
    if (bg) {
        const auto header = bg->ToString();
        const auto validation = ugrpc::impl::ValidateMetadata(ugrpc::impl::kXBaggage, header);
        if (!validation.has_value()) {
            LOG_LIMITED_WARNING() << "Skipping baggage: " << validation.error();
            return;
        }
        LOG_DEBUG() << "Send baggage " << header;
        auto& client_context = context.GetClientContext();
        client_context.AddMetadata(ugrpc::impl::kXBaggage, ugrpc::impl::ToGrpcString(header));
    }
}

}  // namespace ugrpc::client::middlewares::baggage

USERVER_NAMESPACE_END
