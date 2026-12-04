#include <userver/clients/http/request.hpp>

#include <string>
#include <string_view>
#include <vector>

#include <gmock/gmock.h>

#include <userver/baggage/baggage_manager.hpp>
#include <userver/clients/http/client.hpp>
#include <userver/clients/http/error.hpp>
#include <userver/clients/http/middlewares/base.hpp>
#include <userver/clients/http/response.hpp>
#include <userver/clients/http/response_future.hpp>
#include <userver/engine/subprocess/environment_variables.hpp>
#include <userver/http/common_headers.hpp>
#include <userver/utils/not_null.hpp>

#include <userver/utest/http_client.hpp>
#include <userver/utest/http_server_mock.hpp>
#include <userver/utest/utest.hpp>

USERVER_NAMESPACE_BEGIN

UTEST(HttpClient, InvalidUserAgentIsClientError) {
    const auto http_client = utest::CreateHttpClient();
    auto request = http_client->CreateRequest();

    EXPECT_THAT(
        [&] { request.user_agent(std::string(1, '\0')); },
        testing::Throws<clients::http::BadArgumentException>(
            testing::Property(&clients::http::BaseException::GetErrorKind, clients::http::ErrorKind::kClient)
        )
    );
}

UTEST(HttpClient, RejectsInvalidInheritedBaggageBeforeMiddleware) {
    class ObservingMiddleware final : public clients::http::MiddlewareBase {
    public:
        void HookCreateSpan(clients::http::MiddlewareRequest&, tracing::Span&) override { called = true; }

        bool called{false};
    };

    ObservingMiddleware middleware;
    const std::vector<utils::NotNull<clients::http::MiddlewareBase*>> middlewares{middleware};
    const auto http_client = utest::CreateHttpClient();
    auto request = http_client->CreateRequest().get("http://localhost");
    request.SetMiddlewaresList(middlewares);
    baggage::kInheritedBaggage.Set(baggage::Baggage{std::string{"key=value"} + '\0', {"key"}});

    UASSERT_THROW((void)request.async_perform(), clients::http::BadArgumentException);
    EXPECT_FALSE(middleware.called);
}

UTEST(HttpClient, MiddlewareCanClearInheritedBaggage) {
    class ClearingMiddleware final : public clients::http::MiddlewareBase {
    public:
        void HookCreateSpan(clients::http::MiddlewareRequest&, tracing::Span&) override {
            baggage::BaggageManager::ResetBaggage();
        }
    };

    const utest::HttpServerMock server{[](const utest::HttpServerMock::HttpRequest& request) {
        EXPECT_FALSE(request.headers.contains(http::headers::kXBaggage));
        return utest::HttpServerMock::HttpResponse{};
    }};
    ClearingMiddleware middleware;
    const std::vector<utils::NotNull<clients::http::MiddlewareBase*>> middlewares{middleware};
    const auto http_client = utest::CreateHttpClient();
    auto request = http_client->CreateRequest().get(server.GetBaseUrl()).timeout(utest::kMaxTestWaitTime);
    request.SetMiddlewaresList(middlewares);
    baggage::kInheritedBaggage.Set(baggage::Baggage{"key=value", {"key"}});

    EXPECT_TRUE(request.perform()->IsOk());
}

UTEST(HttpClient, RejectsInvalidBaggageSetByMiddleware) {
    class InvalidBaggageMiddleware final : public clients::http::MiddlewareBase {
    public:
        void HookCreateSpan(clients::http::MiddlewareRequest&, tracing::Span&) override {
            baggage::kInheritedBaggage.Set(baggage::Baggage{std::string{"key=value"} + '\0', {"key"}});
        }
    };

    InvalidBaggageMiddleware middleware;
    const std::vector<utils::NotNull<clients::http::MiddlewareBase*>> middlewares{middleware};
    const auto http_client = utest::CreateHttpClient();
    auto request = http_client->CreateRequest().get("http://localhost");
    request.SetMiddlewaresList(middlewares);

    UASSERT_THROW((void)request.async_perform(), clients::http::BadArgumentException);
}

UTEST(HttpClient, RejectedHeadersLeaveRequestUnchanged) {
    const engine::subprocess::EnvironmentVariablesScope env_scope;
    engine::subprocess::UnsetEnvironmentVariable("no_proxy");
    engine::subprocess::UnsetEnvironmentVariable("NO_PROXY");
    const utest::HttpServerMock proxy{[](const utest::HttpServerMock::HttpRequest& request) {
        EXPECT_EQ(request.headers.at(std::string_view{"X-Origin-Existing"}), "keep");
        EXPECT_EQ(request.headers.at(std::string_view{"X-Proxy-Existing"}), "keep");
        EXPECT_FALSE(request.headers.contains(std::string_view{"X-Origin-Prefix"}));
        EXPECT_FALSE(request.headers.contains(std::string_view{"X-Proxy-Prefix"}));
        return utest::HttpServerMock::HttpResponse{};
    }};
    auto http_client = utest::CreateHttpClient();
    auto request =
        http_client->CreateRequest()
            .get("http://origin.invalid/")
            .proxy(proxy.GetBaseUrl())
            .headers({{"X-Origin-Existing", "keep"}})
            .proxy_headers({{"X-Proxy-Existing", "keep"}})
            .timeout(utest::kMaxTestWaitTime);

    const std::string invalid_value{"a\0b", 3};
    UASSERT_THROW(
        request.headers({{"X-Origin-Prefix", "partial"}, {http::headers::kUserAgent, invalid_value}}),
        clients::http::BadArgumentException
    );
    UASSERT_THROW(
        request.proxy_headers({{"X-Proxy-Prefix", "partial"}, {"X-Rejected", invalid_value}}),
        clients::http::BadArgumentException
    );
    EXPECT_TRUE(request.perform()->IsOk());
}

UTEST(HttpClient, HeadersWithLineBreaksRejected) {
    auto http_client = utest::CreateHttpClient();
    auto request = http_client->CreateRequest();
    const clients::http::Headers bad_name{{"X-Bad\rName", "value"}};
    const clients::http::Request::Cookies bad_cookie{{"key", "bad\nvalue"}};
    UEXPECT_THROW(request.headers(bad_name), clients::http::BadArgumentException);
    UEXPECT_THROW(request.proxy_headers(bad_name), clients::http::BadArgumentException);
    UEXPECT_THROW(request.user_agent("agent\rname"), clients::http::BadArgumentException);
    UEXPECT_THROW(request.cookies(bad_cookie), clients::http::BadArgumentException);
}

USERVER_NAMESPACE_END
