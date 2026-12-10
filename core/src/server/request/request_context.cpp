#include <userver/server/request/request_context.hpp>

#include <server/request/internal_request_context.hpp>

USERVER_NAMESPACE_BEGIN

namespace server::request {

class RequestContext::Impl final {
public:
    utils::AnyStorage<StorageContext>& GetStorageContext() noexcept USERVER_IMPL_LIFETIME_BOUND {
        return storage_context_;
    }
    const utils::AnyStorage<StorageContext>& GetStorageContext() const noexcept USERVER_IMPL_LIFETIME_BOUND {
        return storage_context_;
    }

    impl::InternalRequestContext& GetInternalContext() noexcept;
    const impl::InternalRequestContext& GetInternalContext() const noexcept;

private:
    utils::AnyStorage<StorageContext> storage_context_;
    impl::InternalRequestContext internal_context_;
};

impl::InternalRequestContext& RequestContext::Impl::GetInternalContext() noexcept { return internal_context_; }

const impl::InternalRequestContext& RequestContext::Impl::GetInternalContext() const noexcept {
    return internal_context_;
}

RequestContext::RequestContext() = default;

RequestContext::RequestContext(RequestContext&&) noexcept = default;

RequestContext::~RequestContext() = default;

const dynamic_config::Snapshot& RequestContext::GetInitialDynamicConfig() const {
    return impl_->GetInternalContext().GetConfigSnapshot();
}

utils::AnyStorage<StorageContext>& RequestContext::GetStorageContext() noexcept USERVER_IMPL_LIFETIME_BOUND {
    return impl_->GetStorageContext();
}

const utils::AnyStorage<StorageContext>& RequestContext::GetStorageContext() const
    noexcept USERVER_IMPL_LIFETIME_BOUND {
    return impl_->GetStorageContext();
}

void RequestContext::SetHandlerMetricsShard(std::string_view path, utils::statistics::LabelsSpan labels) {
    impl_->GetInternalContext().SetHandlerMetricsShard(path, labels);
}

impl::InternalRequestContext& RequestContext::GetInternalContext() noexcept { return impl_->GetInternalContext(); }

}  // namespace server::request

USERVER_NAMESPACE_END
