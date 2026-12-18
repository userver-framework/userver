#pragma once

#include <userver/logging/access_tskv_log_extra.hpp>
#include <userver/logging/fwd.hpp>
#include <userver/logging/impl/access_tskv_log_extra_registry.hpp>

#include <userver/ugrpc/server/middlewares/base.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::server::middlewares::access_log {

inline const utils::AnyStorageDataTag<StorageContext, logging::AccessTskvLogExtra> kAccessTskvLogExtraTag;

struct Settings final {
    logging::TextLoggerPtr access_tskv_logger;
    const logging::impl::AccessTskvLogExtraRegistry& access_tskv_registry;
};

class Middleware final : public MiddlewareBase {
public:
    explicit Middleware(Settings&& settings);

    void PostCallFinish(MiddlewareCallContext& context, const std::optional<grpc::Status>& status) const override;

private:
    logging::TextLoggerPtr logger_;
    const logging::impl::AccessTskvLogExtraRegistry& registry_;
};

}  // namespace ugrpc::server::middlewares::access_log

USERVER_NAMESPACE_END
