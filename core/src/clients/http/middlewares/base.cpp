#include <userver/clients/http/middlewares/base.hpp>

#include <clients/http/request_state.hpp>
#include <userver/clients/http/impl/middleware_request_backend.hpp>
#include <userver/utils/algo.hpp>

USERVER_NAMESPACE_BEGIN

namespace clients::http {

impl::MiddlewareRequestBackend::~MiddlewareRequestBackend() = default;

MiddlewareRequest::MiddlewareRequest(RequestState& state)
    : state_(&state)
{}

MiddlewareRequest::MiddlewareRequest(impl::MiddlewareRequestBackend& backend)
    : alternative_(&backend)
{}

void MiddlewareRequest::SetHeader(std::string_view name, std::string_view value) {
    if (alternative_) {
        alternative_->SetHeader(name, value);
        return;
    }
    state_->easy().add_header(
        name,
        value,
        curl::easy::EmptyHeaderAction::kDoNotSend,
        curl::easy::DuplicateHeaderAction::kReplace
    );
}

void MiddlewareRequest::AddQueryParams(std::string_view params) {
    if (alternative_) {
        alternative_->AddQueryParams(params);
        return;
    }
    const auto& url = state_->easy().get_original_url();
    if (url.find('?') != std::string::npos) {
        state_->easy().set_url(utils::StrCat(url, "&", params));
    } else {
        state_->easy().set_url(utils::StrCat(url, "?", params));
    }
}

void MiddlewareRequest::SetTimeout(std::chrono::milliseconds ms) {
    if (alternative_) {
        alternative_->SetTimeout(ms);
        return;
    }
    state_->set_timeout(ms.count());
    state_->SetEasyTimeout(ms);
}

void MiddlewareRequest::SetProxy(utils::zstring_view value) {
    if (alternative_) {
        alternative_->SetProxy(value);
        return;
    }
    state_->proxy(value);
}

bool MiddlewareRequest::IsProxySet() const { return alternative_ ? alternative_->IsProxySet() : state_->IsProxySet(); }

const std::string& MiddlewareRequest::GetOriginalUrl() const {
    return alternative_ ? alternative_->GetOriginalUrl() : state_->easy().get_original_url();
}

HttpMethod MiddlewareRequest::GetMethod() const noexcept {
    return alternative_ ? alternative_->GetMethod() : state_->GetMethod();
}

std::optional<std::string_view> MiddlewareRequest::GetUrlTemplate() const noexcept {
    return alternative_ ? alternative_->GetUrlTemplate() : state_->GetUrlTemplate();
}

MiddlewareBase::MiddlewareBase() = default;

MiddlewareBase::~MiddlewareBase() = default;

void MiddlewareBase::HookPerformRequest(MiddlewareRequest&) {}

void MiddlewareBase::HookCreateSpan(MiddlewareRequest&, tracing::Span&) {}

void MiddlewareBase::HookOnCompleted(MiddlewareRequest&, Response&) {}

void MiddlewareBase::HookOnError(MiddlewareRequest&, std::error_code) {}

void MiddlewareBase::HookOnRequestFinished(const MiddlewareRequest&, const tracing::Span&) noexcept {}

bool MiddlewareBase::HookOnRetry(MiddlewareRequest&) { return true; }

}  // namespace clients::http

USERVER_NAMESPACE_END
