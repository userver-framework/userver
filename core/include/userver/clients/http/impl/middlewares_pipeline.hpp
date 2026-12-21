#pragma once

#include <system_error>

#include <userver/clients/http/middlewares/base.hpp>
#include <userver/utils/not_null.hpp>
#include <userver/utils/span.hpp>

USERVER_NAMESPACE_BEGIN

namespace clients::http::impl {

class MiddlewaresPipeline final {
public:
    MiddlewaresPipeline();

    explicit MiddlewaresPipeline(utils::span<const utils::NotNull<MiddlewareBase*>> middlewares);

    void HookPerformRequest(MiddlewareRequest request);

    void HookCreateSpan(MiddlewareRequest request, tracing::Span& span);

    void HookOnCompleted(MiddlewareRequest request, Response& response);

    void HookOnError(MiddlewareRequest request, std::error_code ec);

    void HookOnRequestFinished(MiddlewareRequest request, const tracing::Span& span) noexcept;

    bool HookOnRetry(MiddlewareRequest request);

private:
    utils::span<const utils::NotNull<MiddlewareBase*>> middlewares_;
};

}  // namespace clients::http::impl

USERVER_NAMESPACE_END
