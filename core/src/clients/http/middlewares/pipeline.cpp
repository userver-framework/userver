#include <userver/clients/http/impl/middlewares_pipeline.hpp>

#include <ranges>

USERVER_NAMESPACE_BEGIN

namespace clients::http::impl {

MiddlewaresPipeline::MiddlewaresPipeline() = default;

MiddlewaresPipeline::MiddlewaresPipeline(utils::span<const utils::NotNull<MiddlewareBase*>> middlewares)
    : middlewares_(middlewares)
{}

void MiddlewaresPipeline::HookCreateSpan(MiddlewareRequest req, tracing::Span& span) {
    for (const auto& middleware : middlewares_) {
        middleware->HookCreateSpan(req, span);
    }
}

void MiddlewaresPipeline::HookOnCompleted(MiddlewareRequest req, Response& response) {
    // NOLINTNEXTLINE(modernize-loop-convert)
    for (const auto& middleware : middlewares_ | std::views::reverse) {
        middleware->HookOnCompleted(req, response);
    }
}

void MiddlewaresPipeline::HookOnError(MiddlewareRequest req, std::error_code ec) {
    // NOLINTNEXTLINE(modernize-loop-convert)
    for (const auto& middleware : middlewares_ | std::views::reverse) {
        middleware->HookOnError(req, ec);
    }
}

void MiddlewaresPipeline::HookOnRequestFinished(MiddlewareRequest req, const tracing::Span& span) noexcept {
    // NOLINTNEXTLINE(modernize-loop-convert)
    for (const auto& middleware : middlewares_ | std::views::reverse) {
        middleware->HookOnRequestFinished(req, span);
    }
}

bool MiddlewaresPipeline::HookOnRetry(MiddlewareRequest req) {
    for (const auto& middleware : middlewares_) {
        if (!middleware->HookOnRetry(req)) {
            return false;
        }
    }
    return true;
}

void MiddlewaresPipeline::HookPerformRequest(MiddlewareRequest req) {
    for (const auto& middleware : middlewares_) {
        middleware->HookPerformRequest(req);
    }
}

}  // namespace clients::http::impl

USERVER_NAMESPACE_END
