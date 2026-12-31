#include <userver/utest/utest.hpp>

#include <functional>
#include <utility>
#include <vector>

#include <userver/http/common_headers.hpp>
#include <userver/utest/http_client.hpp>
#include <userver/utest/http_server_mock.hpp>

#include <clients/operation/client_impl.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

UTEST(Operation, OperationId) {
    auto http_client = utest::CreateHttpClient();
    ::clients::operation::ClientImpl client(
        {
            "",
        },
        *http_client
    );

    if (false) {
        // Dead code intentionally
        [[maybe_unused]] ::clients::operation::mytest::Response200 response = client.MyTest({});
    }
}

UTEST(Operation, SendsDeclaredMethods) {
    using clients::http::HttpMethod;
    std::vector<HttpMethod> received;
    const utest::HttpServerMock server([&](const utest::HttpServerMock::HttpRequest& request) {
        received.push_back(request.method);
        if (request.path == "/verbs-with-body") {
            EXPECT_EQ(request.body, R"("payload")");
            EXPECT_EQ(request.headers.at(http::headers::kContentType), "application/json");
        } else {
            EXPECT_TRUE(request.body.empty());
        }
        return utest::HttpServerMock::HttpResponse{};
    });
    auto http_client = utest::CreateHttpClient();
    ::clients::operation::ClientImpl client({server.GetBaseUrl()}, *http_client);
    const std::vector<std::pair<HttpMethod, std::function<void()>>> calls = {
        {HttpMethod::kGet, [&] { client.BodylessGet(); }},
        {HttpMethod::kPost, [&] { client.BodylessPost(); }},
        {HttpMethod::kPut, [&] { client.BodylessPut(); }},
        {HttpMethod::kPatch, [&] { client.BodylessPatch(); }},
        {HttpMethod::kDelete, [&] { client.BodylessDelete(); }},
        {HttpMethod::kHead, [&] { client.BodylessHead(); }},
        {HttpMethod::kOptions, [&] { client.BodylessOptions(); }},
        {HttpMethod::kPost, [&] { client.WithBodyPost({"payload"}); }},
        {HttpMethod::kPut, [&] { client.WithBodyPut({"payload"}); }},
        {HttpMethod::kPatch, [&] { client.WithBodyPatch({"payload"}); }},
        {HttpMethod::kDelete, [&] { client.WithBodyDelete({"payload"}); }},
    };
    for (const auto& [expected, call] : calls) {
        const auto before = received.size();
        call();
        ASSERT_EQ(received.size(), before + 1);
        EXPECT_EQ(received.back(), expected);
    }
}

}  // namespace

USERVER_NAMESPACE_END
