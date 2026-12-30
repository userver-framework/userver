#include <chrono>
#include <memory>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <fmt/format.h>
#include <gmock/gmock.h>

#include <engine/io/tests/net_listener.hpp>
#include <userver/engine/async.hpp>
#include <userver/engine/deadline.hpp>
#include <userver/engine/io/socket.hpp>
#include <userver/http/common_headers.hpp>
#include <userver/server/http/http_method.hpp>
#include <userver/server/http/http_request_builder.hpp>
#include <userver/server/http/http_response.hpp>
#include <userver/server/http/http_response_body_stream.hpp>
#include <userver/utest/utest.hpp>
#include <userver/utils/text_light.hpp>

#include <server/request/response_data_accounter.hpp>

#include <server/http/http_response_impl.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

struct ResponseContext final {
    std::shared_ptr<server::http::HttpRequest> request;
    server::http::HttpResponseImpl& response;

    explicit ResponseContext(server::request::ResponseDataAccounter& accounter)
        : request(server::http::HttpRequestBuilder{accounter}.Build()),
          response(server::http::GetHttpResponseImpl(*request))
    {}
};

std::string SendAndReadResponse(server::http::HttpResponseImpl& response) {
    const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
    auto [server, client] = engine::io::tests::TcpListener{}.MakeSocketPair(deadline);
    auto send_task = engine::AsyncNoTracing(
        [&response](engine::io::Socket socket) { response.SendResponse(socket); },
        std::move(server)
    );

    std::string reply(4096, '\0');
    reply.resize(client.RecvAll(reply.data(), reply.size(), deadline));
    send_task.Get();
    return reply;
}

std::vector<std::string_view> GetContentLengthValues(std::string_view reply) {
    constexpr std::string_view kPrefix = "Content-Length:";
    const auto headers = reply.substr(0, reply.find("\r\n\r\n"));
    std::vector<std::string_view> values;
    for (const auto line : utils::text::SplitIntoStringViewVector(headers, "\r\n")) {
        if (utils::text::ICaseStartsWith(line, kPrefix)) {
            values.push_back(utils::text::TrimView(line.substr(kPrefix.size())));
        }
    }
    return values;
}

std::vector<std::string_view> GetSetCookieValues(std::string_view reply) {
    constexpr std::string_view kPrefix = "Set-Cookie: ";
    const auto headers = reply.substr(0, reply.find("\r\n\r\n"));
    std::vector<std::string_view> values;
    for (const auto line : utils::text::SplitIntoStringViewVector(headers, "\r\n")) {
        if (line.starts_with(kPrefix)) {
            values.push_back(line.substr(kPrefix.size()));
        }
    }
    return values;
}

TEST(HttpResponse, ThrottleHostnameDisabledByDefault) {
    server::request::ResponseDataAccounter accounter;
    const ResponseContext context{accounter};

    context.response.SetThrottleReason("rate limit", std::string{http::headers::ratelimit_reason::kGlobal});

    EXPECT_FALSE(context.response.HasHeader(http::headers::kXYaTaxiRatelimitedBy));
    EXPECT_EQ(
        context.response.GetHeader(http::headers::kXYaTaxiRatelimitReason),
        http::headers::ratelimit_reason::kGlobal
    );
}

TEST(HttpResponse, ThrottleHeadersExplicitlyEnabled) {
    server::request::ResponseDataAccounter accounter;
    const ResponseContext context{accounter};
    context.response.AllowSetResponseRatelimitedBy(true);

    context.response.SetThrottleReason("rate limit", std::string{http::headers::ratelimit_reason::kGlobal});

    EXPECT_FALSE(context.response.GetHeader(http::headers::kXYaTaxiRatelimitedBy).empty());
    EXPECT_EQ(
        context.response.GetHeader(http::headers::kXYaTaxiRatelimitReason),
        http::headers::ratelimit_reason::kGlobal
    );
}

TEST(HttpResponse, ThrottleHostnameDisabledPreservesReasonAndStatus) {
    server::request::ResponseDataAccounter accounter;
    const ResponseContext context{accounter};
    context.response.AllowSetResponseRatelimitedBy(false);
    context.response.SetStatus(server::http::HttpStatus::kTooManyRequests);

    context.response
        .SetThrottleReason("pending responses", std::string{http::headers::ratelimit_reason::kMaxPendingResponses});

    EXPECT_FALSE(context.response.HasHeader(http::headers::kXYaTaxiRatelimitedBy));
    EXPECT_EQ(
        context.response.GetHeader(http::headers::kXYaTaxiRatelimitReason),
        http::headers::ratelimit_reason::kMaxPendingResponses
    );
    EXPECT_EQ(context.response.GetStatus(), server::http::HttpStatus::kTooManyRequests);
}

}  // namespace

TEST(ResponseDataAccounter, StartAndStopRequest) {
    server::request::ResponseDataAccounter accounter;
    const auto now = std::chrono::steady_clock::now();

    EXPECT_EQ(accounter.GetPendingResponsesSizeInBytes(), 0);
    EXPECT_EQ(accounter.GetPendingResponsesCount(), 0);

    accounter.StartRequest(now);
    EXPECT_EQ(accounter.GetPendingResponsesSizeInBytes(), 0);
    EXPECT_EQ(accounter.GetPendingResponsesCount(), 1);

    accounter.StartRequest(now);
    EXPECT_EQ(accounter.GetPendingResponsesSizeInBytes(), 0);
    EXPECT_EQ(accounter.GetPendingResponsesCount(), 2);

    accounter.StopRequest(0, now);
    EXPECT_EQ(accounter.GetPendingResponsesSizeInBytes(), 0);
    EXPECT_EQ(accounter.GetPendingResponsesCount(), 1);

    accounter.StopRequest(0, now);
    EXPECT_EQ(accounter.GetPendingResponsesSizeInBytes(), 0);
    EXPECT_EQ(accounter.GetPendingResponsesCount(), 0);
}

TEST(ResponseDataAccounter, ReaccountRequestKeepsCount) {
    server::request::ResponseDataAccounter accounter;
    const auto t0 = std::chrono::steady_clock::now();
    const auto t1 = t0 + std::chrono::milliseconds{5};

    accounter.StartRequest(t0);
    ASSERT_EQ(accounter.GetPendingResponsesCount(), 1);
    ASSERT_EQ(accounter.GetPendingResponsesSizeInBytes(), 0);

    accounter.ReaccountRequest(0, t0, 40, t1);
    EXPECT_EQ(accounter.GetPendingResponsesSizeInBytes(), 40);
    EXPECT_EQ(accounter.GetPendingResponsesCount(), 1);

    accounter.ReaccountRequest(40, t1, 7, t1);
    EXPECT_EQ(accounter.GetPendingResponsesSizeInBytes(), 7);
    EXPECT_EQ(accounter.GetPendingResponsesCount(), 1);

    accounter.StopRequest(7, t1);
    EXPECT_EQ(accounter.GetPendingResponsesSizeInBytes(), 0);
    EXPECT_EQ(accounter.GetPendingResponsesCount(), 0);
}

TEST(HttpResponse, AccounterStartsOnConstruction) {
    server::request::ResponseDataAccounter accounter;

    {
        const ResponseContext context{accounter};
        EXPECT_EQ(accounter.GetPendingResponsesSizeInBytes(), 0);
        EXPECT_EQ(accounter.GetPendingResponsesCount(), 1);
        EXPECT_TRUE(context.response.GetData().empty());
    }

    EXPECT_EQ(accounter.GetPendingResponsesSizeInBytes(), 0);
    EXPECT_EQ(accounter.GetPendingResponsesCount(), 0);
}

TEST(HttpResponse, AccounterTracksSetData) {
    server::request::ResponseDataAccounter accounter;
    ResponseContext context{accounter};

    const std::string body = "test data";
    context.response.SetData(body);

    EXPECT_EQ(context.response.GetData(), body);
    EXPECT_EQ(accounter.GetPendingResponsesSizeInBytes(), body.size());
    EXPECT_EQ(accounter.GetPendingResponsesCount(), 1);
}

TEST(HttpResponse, AccounterSetDataReplacesPendingSize) {
    server::request::ResponseDataAccounter accounter;
    ResponseContext context{accounter};

    context.response.SetData("hi");
    EXPECT_EQ(accounter.GetPendingResponsesSizeInBytes(), 2);
    EXPECT_EQ(accounter.GetPendingResponsesCount(), 1);

    context.response.SetData("hello world");
    EXPECT_EQ(accounter.GetPendingResponsesSizeInBytes(), 11);
    EXPECT_EQ(accounter.GetPendingResponsesCount(), 1);

    context.response.SetData("");
    EXPECT_EQ(accounter.GetPendingResponsesSizeInBytes(), 0);
    EXPECT_EQ(accounter.GetPendingResponsesCount(), 1);
}

TEST(HttpResponse, AccounterStopsOnSetSent) {
    server::request::ResponseDataAccounter accounter;
    ResponseContext context{accounter};

    const std::string body = "payload";
    context.response.SetData(body);
    ASSERT_EQ(accounter.GetPendingResponsesSizeInBytes(), body.size());
    ASSERT_EQ(accounter.GetPendingResponsesCount(), 1);

    context.response.SetSent(body.size());

    EXPECT_TRUE(context.response.IsSent());
    EXPECT_EQ(context.response.GetBytesSent(), body.size());
    EXPECT_EQ(accounter.GetPendingResponsesSizeInBytes(), 0);
    EXPECT_EQ(accounter.GetPendingResponsesCount(), 0);
}

TEST(HttpResponse, AccounterStopsOnSetSendFailed) {
    server::request::ResponseDataAccounter accounter;
    {
        ResponseContext context{accounter};
        context.response.SetData("payload");
        ASSERT_EQ(accounter.GetPendingResponsesCount(), 1);
        ASSERT_EQ(accounter.GetPendingResponsesSizeInBytes(), 7);
    }
    EXPECT_EQ(accounter.GetPendingResponsesSizeInBytes(), 0);
    EXPECT_EQ(accounter.GetPendingResponsesCount(), 0);
}

TEST(HttpResponse, AccounterMultipleResponses) {
    server::request::ResponseDataAccounter accounter;

    auto first = std::make_unique<ResponseContext>(accounter);
    first->response.SetData("aaa");
    EXPECT_EQ(accounter.GetPendingResponsesSizeInBytes(), 3);
    EXPECT_EQ(accounter.GetPendingResponsesCount(), 1);

    auto second = std::make_unique<ResponseContext>(accounter);
    second->response.SetData("bbbb");
    EXPECT_EQ(accounter.GetPendingResponsesSizeInBytes(), 7);
    EXPECT_EQ(accounter.GetPendingResponsesCount(), 2);

    first->response.SetSent(3);
    EXPECT_EQ(accounter.GetPendingResponsesSizeInBytes(), 4);
    EXPECT_EQ(accounter.GetPendingResponsesCount(), 1);

    second.reset();
    EXPECT_EQ(accounter.GetPendingResponsesSizeInBytes(), 0);
    EXPECT_EQ(accounter.GetPendingResponsesCount(), 0);
}

TEST(HttpResponse, IsLimitReached) {
    server::request::ResponseDataAccounter accounter;
    accounter.SetMaxPendingResponsesSizeInBytes(10);

    ResponseContext small{accounter};
    EXPECT_FALSE(small.response.IsLimitReached());
    small.response.SetData(std::string(9, 'x'));
    EXPECT_FALSE(small.response.IsLimitReached());
    small.response.SetSent(9);

    ResponseContext exact{accounter};
    exact.response.SetData(std::string(10, 'x'));
    EXPECT_TRUE(exact.response.IsLimitReached());
}

TEST(HttpResponse, SetSharedDataAvoidsCopy) {
    server::request::ResponseDataAccounter accounter;
    ResponseContext context{accounter};

    auto body = std::make_shared<const std::string>("shared-payload");
    const auto* data_ptr = body->data();
    context.response.SetSharedData(body);

    EXPECT_EQ(context.response.GetData(), "shared-payload");
    EXPECT_EQ(context.response.GetData().data(), data_ptr);
    EXPECT_EQ(accounter.GetPendingResponsesSizeInBytes(), body->size());

    auto extracted = context.response.ExtractData();
    EXPECT_EQ(extracted.View(), "shared-payload");
    EXPECT_EQ(extracted.View().data(), data_ptr);
}

TEST(HttpResponse, ExtractDataMovesOwnedBody) {
    server::request::ResponseDataAccounter accounter;
    ResponseContext context{accounter};

    context.response.SetData("owned-payload");
    auto extracted = context.response.ExtractData();
    EXPECT_EQ(extracted.View(), "owned-payload");
    EXPECT_TRUE(context.response.GetData().empty());
}

UTEST(HttpResponse, Smoke) {
    server::request::ResponseDataAccounter accounter;
    const ResponseContext context{accounter};
    auto& response = context.response;

    constexpr std::string_view kBody = "test data";
    response.SetData(std::string{kBody});
    response.SetStatus(server::http::HttpStatus::kOk);
    response.SetHeader(http::headers::kContentLength, "12345");

    const auto reply = SendAndReadResponse(response);
    constexpr std::string_view expected_header = "HTTP/1.1 200 OK\r\n";
    ASSERT_EQ(reply.substr(0, expected_header.size()), expected_header);
    EXPECT_THAT(GetContentLengthValues(reply), testing::ElementsAre("9"));
    EXPECT_EQ(response.GetHeader(http::headers::kContentLength), "12345");

    EXPECT_EQ(reply.substr(reply.size() - 4 - kBody.size()), fmt::format("\r\n\r\n{}", kBody));
}

UTEST(HttpResponse, StreamedContentLength) {
    server::request::ResponseDataAccounter accounter;
    const ResponseContext context{accounter};
    auto& response = context.response;
    response.SetSystemHeadersEnd();
    response.SetHeader(http::headers::kContentLength, "12345");
    {
        server::http::ResponseBodyStream stream{response};
        stream.SetEndOfHeaders();
        stream.PushBodyChunk("body", engine::Deadline{});
    }

    const auto reply = SendAndReadResponse(response);
    EXPECT_THAT(reply, testing::HasSubstr("\r\nTransfer-Encoding: chunked\r\n"));
    EXPECT_THAT(GetContentLengthValues(reply), testing::IsEmpty());
    EXPECT_EQ(response.GetHeader(http::headers::kContentLength), "12345");
}

UTEST(HttpResponse, CookiesSentInSetOrder) {
    server::request::ResponseDataAccounter accounter;
    const ResponseContext context{accounter};

    // Enough cookies for the map to rehash several times; names out of any
    // lexicographic or hash order.
    std::vector<std::string> expected;
    for (int i = 32; i > 0; --i) {
        auto name = fmt::format("c{}", (i * 7) % 33);
        context.response.SetCookie(server::http::Cookie{name, "v"});
        expected.push_back(name + "=v");
    }
    // A cookie that was already set keeps its value and its place.
    context.response.SetCookie(server::http::Cookie{"c7", "other"});

    EXPECT_THAT(GetSetCookieValues(SendAndReadResponse(context.response)), testing::ElementsAreArray(expected));
}

UTEST(HttpResponse, ClearCookiesResetsOrder) {
    server::request::ResponseDataAccounter accounter;
    const ResponseContext context{accounter};

    context.response.SetCookie(server::http::Cookie{"a", "1"});
    context.response.SetCookie(server::http::Cookie{"b", "2"});
    context.response.ClearCookies();
    context.response.SetCookie(server::http::Cookie{"c", "3"});
    context.response.SetCookie(server::http::Cookie{"a", "4"});

    EXPECT_THAT(GetSetCookieValues(SendAndReadResponse(context.response)), testing::ElementsAre("c=3", "a=4"));
}

UTEST(HttpResponse, FollowsRequestFieldsSetAfterConstruction) {
    const auto test_deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);

    server::request::ResponseDataAccounter accounter;
    auto request = server::http::HttpRequestBuilder{accounter}.SetHttpMajor(1).SetHttpMinor(0).SetIsFinal(true).Build();
    auto& response = server::http::GetHttpResponseImpl(*request);
    response.SetStatus(server::http::HttpStatus::kOk);

    auto [server, client] = engine::io::tests::TcpListener{}.MakeSocketPair(test_deadline);
    auto send_task = engine::AsyncNoTracing(
        [](auto&& response, auto&& socket) { response.SendResponse(socket); },
        std::ref(response),
        std::move(server)
    );

    std::vector<char> buffer(4096, '\0');
    const auto reply_size = client.RecvAll(buffer.data(), buffer.size(), test_deadline);

    const std::string_view reply{buffer.data(), reply_size};
    constexpr std::string_view expected_header = "HTTP/1.0 200 OK\r\n";
    ASSERT_EQ(reply.substr(0, expected_header.size()), expected_header);
    EXPECT_THAT(reply, testing::HasSubstr(fmt::format("\r\n{}: close\r\n", http::headers::kConnection)));
}

UTEST(HttpResponse, AccounterLifetimeIfNotSent) {
    auto accounter = std::make_unique<server::request::ResponseDataAccounter>();
    const auto request = server::http::HttpRequestBuilder{*accounter}.Build();
    server::http::GetHttpResponseImpl(*request).SetSendFailed();
    accounter.reset();
    // Now we just should not crash
}

UTEST(HttpResponse, AccounterLifetimeIfSent) {
    const auto test_deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
    auto accounter = std::make_unique<server::request::ResponseDataAccounter>();

    const auto request = server::http::HttpRequestBuilder{*accounter}.Build();
    auto& response = server::http::GetHttpResponseImpl(*request);

    const std::string body = "test data";
    response.SetData(body);
    response.SetStatus(server::http::HttpStatus::kOk);

    auto [server, client] = engine::io::tests::TcpListener{}.MakeSocketPair(test_deadline);
    auto send_task = engine::AsyncNoTracing(
        [](auto&& response, auto&& socket) { response.SendResponse(socket); },
        std::ref(response),
        std::move(server)
    );

    std::string buffer(4096, '\0');
    const auto reply_size = client.RecvAll(buffer.data(), buffer.size(), test_deadline);
    buffer.resize(reply_size);

    EXPECT_THAT(buffer, testing::HasSubstr(body));

    accounter.reset();
    // Now we just should not crash
}

class HttpResponseBody : public testing::TestWithParam<int> {};

UTEST_P(HttpResponseBody, ForbiddenBody) {
    const auto test_deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);

    server::request::ResponseDataAccounter accounter;
    auto request = server::http::HttpRequestBuilder{accounter}.Build();
    auto& response = server::http::GetHttpResponseImpl(*request);

    response.SetData("test data");
    response.SetStatus(static_cast<server::http::HttpStatus>(GetParam()));

    auto [server, client] = engine::io::tests::TcpListener{}.MakeSocketPair(test_deadline);
    auto send_task = engine::AsyncNoTracing(
        [](auto&& response, auto&& socket) { response.SendResponse(socket); },
        std::ref(response),
        std::move(server)
    );

    std::vector<char> buffer(4096, '\0');
    const auto reply_size = client.RecvAll(buffer.data(), buffer.size(), test_deadline);

    const std::string_view reply{buffer.data(), reply_size};
    const std::string expected_header = "HTTP/1.1 " + std::to_string(GetParam()) + " ";
    ASSERT_EQ(reply.substr(0, expected_header.size()), expected_header);
    EXPECT_THAT(reply, testing::Not(testing::HasSubstr(http::headers::kContentLength)));
    EXPECT_EQ(reply.substr(reply.size() - 4), "\r\n\r\n");
}

INSTANTIATE_UTEST_SUITE_P(HttpResponseForbiddenBody, HttpResponseBody, testing::Values(100, 101, 150, 199, 304, 204));

UTEST(HttpResponse, NoStreamedBodyForHeadRequest) {
    constexpr std::string_view kHeadersEnd = "\r\n\r\n";

    server::request::ResponseDataAccounter accounter;
    const auto request = server::http::HttpRequestBuilder{accounter}.SetMethod(server::http::HttpMethod::kHead).Build();
    auto& response = server::http::GetHttpResponseImpl(*request);
    response.SetStatus(server::http::HttpStatus::kOk);

    {
        server::http::ResponseBodyStream body_stream{response};
        body_stream.SetEndOfHeaders();
        body_stream.PushBodyChunk("streamed data", engine::Deadline::FromDuration(utest::kMaxTestWaitTime));
    }

    const auto reply = SendAndReadResponse(response);
    const auto headers_end = reply.find(kHeadersEnd);
    ASSERT_NE(headers_end, std::string::npos);
    EXPECT_EQ(reply.size(), headers_end + kHeadersEnd.size());
}

TEST(HttpResponse, HeadStreamDoesNotQueueBodyChunks) {
    server::request::ResponseDataAccounter accounter;
    const auto request = server::http::HttpRequestBuilder{accounter}.SetMethod(server::http::HttpMethod::kHead).Build();
    auto& response = server::http::GetHttpResponseImpl(*request);

    response.SetStreamBody();
    const auto producer = response.GetBodyProducer();

    EXPECT_FALSE(std::get<server::http::HttpResponseImpl::Queue::Producer>(producer).PushNoblock("streamed data"));
}

TEST(HttpResponse, Headers) {
    constexpr http::headers::PredefinedHeader kMissingHeader{"nonexistent-header"};

    server::request::ResponseDataAccounter accounter{};
    auto request = server::http::HttpRequestBuilder{accounter}.Build();
    auto& response = server::http::GetHttpResponseImpl(*request);
    response.SetHeader(http::headers::kContentType, "text/plain");
    response.SetHeader(http::headers::kETag, "");

    const auto& header = response.GetHeader("nonexistent-header");
    const auto present_header = response.TryGetHeader("CONTENT-TYPE");
    const auto present_predefined_header = response.TryGetHeader(http::headers::kContentType);
    const auto empty_header = response.TryGetHeader("etag");
    const auto empty_predefined_header = response.TryGetHeader(http::headers::kETag);
    const auto missing_header = response.TryGetHeader("nonexistent-header");
    const auto missing_predefined_header = response.TryGetHeader(kMissingHeader);

    EXPECT_TRUE(header.empty());
    EXPECT_THAT(present_header, testing::Optional(testing::Eq("text/plain")));
    EXPECT_THAT(present_predefined_header, testing::Optional(testing::Eq("text/plain")));
    EXPECT_THAT(empty_header, testing::Optional(testing::Eq("")));
    EXPECT_THAT(empty_predefined_header, testing::Optional(testing::Eq("")));
    EXPECT_FALSE(missing_header);
    EXPECT_FALSE(missing_predefined_header);
}

USERVER_NAMESPACE_END
