#include <userver/server/request/request_context.hpp>

#include <optional>
#include <utility>

#include <server/request/internal_request_context.hpp>
#include <userver/utils/assert.hpp>

USERVER_NAMESPACE_BEGIN

namespace server::request {

struct RequestContext::Impl final {
    struct HandlerData final {
        utils::AnyStorage<StorageContext> storage_context;
        impl::InternalRequestContext internal_context;
    };

    HandlerData& GetHandlerData() noexcept {
        UASSERT(handler_data);
        return *handler_data;
    }

    const HandlerData& GetHandlerData() const noexcept {
        UASSERT(handler_data);
        return *handler_data;
    }

    logging::AccessTskvLogExtra access_tskv_log_extra;
    std::optional<HandlerData> handler_data{std::in_place};
};

RequestContext::RequestContext() = default;

RequestContext::RequestContext(utils::impl::InternalTag, RequestContext&& other) noexcept
    : RequestContext(std::move(other))
{}

RequestContext::RequestContext(RequestContext&&) noexcept = default;

RequestContext::~RequestContext() = default;

const dynamic_config::Snapshot& RequestContext::GetInitialDynamicConfig() const {
    return impl_->GetHandlerData().internal_context.GetConfigSnapshot();
}

utils::AnyStorage<StorageContext>& RequestContext::GetStorageContext() noexcept USERVER_IMPL_LIFETIME_BOUND {
    return impl_->GetHandlerData().storage_context;
}

const utils::AnyStorage<StorageContext>& RequestContext::GetStorageContext() const
    noexcept USERVER_IMPL_LIFETIME_BOUND {
    return impl_->GetHandlerData().storage_context;
}

void RequestContext::SetHandlerMetricsShard(std::string_view path, utils::statistics::LabelsSpan labels) {
    GetInternalContext().SetHandlerMetricsShard(path, labels);
}

logging::AccessTskvLogExtra& RequestContext::GetAccessTskvLogExtra() noexcept { return impl_->access_tskv_log_extra; }

const logging::AccessTskvLogExtra& RequestContext::GetAccessTskvLogExtra() const noexcept {
    return impl_->access_tskv_log_extra;
}

void RequestContext::ResetHandlerData(utils::impl::InternalTag) noexcept { impl_->handler_data.reset(); }

impl::InternalRequestContext& RequestContext::GetInternalContext() noexcept {
    return impl_->GetHandlerData().internal_context;
}

}  // namespace server::request

USERVER_NAMESPACE_END
