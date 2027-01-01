#include <ugrpc/client/middlewares/headers_propagator/middleware.hpp>

#include <userver/logging/log.hpp>
#include <userver/server/request/task_inherited_request.hpp>
#include <userver/utils/text.hpp>

#include <ugrpc/impl/rpc_metadata.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::client::middlewares::headers_propagator {

Middleware::Middleware(Settings&& settings)
    : settings_(std::move(settings))
{}

void Middleware::PreStartCall(MiddlewareCallContext& context) const {
    auto& client_context = context.GetClientContext();

    const auto& skip_headers = settings_.skip_headers;

    for (const auto& header : server::request::GetPropagatedHeaders()) {
        auto h = utils::text::ToLower(header.name);
        if (skip_headers.find(h) != skip_headers.end()) {
            continue;
        }
        const auto validation = ugrpc::impl::ValidateMetadata(h, header.value);
        if (!validation.has_value()) {
            LOG_LIMITED_WARNING() << "Skipping propagated header: " << validation.error();
            continue;
        }
        client_context.AddMetadata(std::move(h), std::string{header.value});
    }
}

}  // namespace ugrpc::client::middlewares::headers_propagator

USERVER_NAMESPACE_END
