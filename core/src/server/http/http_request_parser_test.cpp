#include <server/http/http_request_parser.hpp>

#include <cstddef>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <gmock/gmock.h>

#include <server/http/create_parser_test.hpp>
#include <userver/http/common_headers.hpp>
#include <userver/server/http/form_data_arg.hpp>
#include <userver/server/http/http_request_builder.hpp>
#include <userver/server/http/http_response.hpp>
#include <userver/server/http/http_status.hpp>
#include <userver/utest/assert_macros.hpp>
#include <userver/utest/utest.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

constexpr std::string_view kHttpRequestSmall = "GET / HTTP/1.1\r\n\r\n";

constexpr std::string_view kHttpRequestOriginUrl = "GET /foo/bar?query1=value1&query2=value2 HTTP/1.1\r\n\r\n";

constexpr std::string_view
    kFullHttpRequestOriginUrl = "GET http://www.example.org/foo/bar?query1=value1&query2=value2 HTTP/1.1\r\n\r\n";

constexpr std::string_view
    kHttpRequestAbsoluteUrl = "GET http://www.example.org/pub/WWW/TheProject.html HTTP/1.1\r\n\r\n";

constexpr std::string_view kHttpRequestHeadersSimple =
    "GET / HTTP/1.1\r\n"
    "Host: localhost:11235\r\nUser-Agent: curl/7.58.0\r\n\r\n";

constexpr std::string_view kHttpRequestHeadersNoSpaces =
    "GET / HTTP/1.1\r\n"
    "Host:localhost:11235\r\nUser-Agent:curl/7.58.0\r\n\r\n";

constexpr std::string_view kHttpRequestHeadersCaseInsensitive =
    "GET / HTTP/1.1\r\n"
    "hOst: localhost:11235\r\nuser-AGENT: curl/7.58.0\r\n\r\n";

constexpr std::string_view kHttpRequestHeaderValues =
    "GET / HTTP/1.1\r\n"
    "Host: *\"@!%\r\nUser-Agent: [-]{~},/\r\n\r\n";

constexpr std::string_view kHttpRequestBodySimple =
    "GET / HTTP/1.1\r\n"
    "Host: localhost:11235\r\nContent-Length: 4\r\n\r\n"
    "body";

constexpr std::string_view
    kChunkedRequestHead = "POST / HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\n";

constexpr std::string_view kMultipartContentType = "multipart/form-data; boundary=example";
constexpr std::string_view kMultipartBody =
    "--example\r\n"
    "Content-Disposition: form-data; name=\"greeting\"\r\n\r\n"
    "hello\r\n"
    "--example--\r\n";
constexpr std::string_view kEmptyMultipartBody = "--example--\r\n";
constexpr std::string_view kMalformedMultipartBody = "this is not a multipart/form-data body";
// The first part parses and only the truncated second one fails.
constexpr std::string_view kTruncatedMultipartBody =
    "--example\r\n"
    "Content-Disposition: form-data; name=\"greeting\"\r\n\r\n"
    "hello\r\n"
    "--example\r\n"
    "Content-Disposition: form-data; name=\"farewell\"\r\n";

std::shared_ptr<server::http::HttpRequest> ParsePostRequest(std::string_view content_type, std::string_view body) {
    std::shared_ptr<server::http::HttpRequest> request;
    const auto parser = server::CreateTestParser([&request](auto parsed) { request = std::move(parsed); });
    EXPECT_TRUE(parser->Parse(fmt::format(
        "POST / HTTP/1.1\r\nHost: localhost\r\nContent-Type: {}\r\nContent-Length: {}\r\n\r\n{}",
        content_type,
        body.size(),
        body
    )));
    return request;
}

}  // namespace

UTEST(HttpRequestParserParser, Small) {
    bool parsed = false;
    auto parser = server::CreateTestParser([&parsed](std::shared_ptr<server::http::HttpRequest>&& request) {
        parsed = true;

        EXPECT_EQ(request->GetMethod(), server::http::HttpMethod::kGet);

        EXPECT_EQ(request->GetUrl(), "/");

        EXPECT_EQ(request->GetHttpMajor(), 1);
        EXPECT_EQ(request->GetHttpMinor(), 1);
    });

    parser->Parse(kHttpRequestSmall);
    EXPECT_EQ(parsed, true);
}

UTEST(HttpRequestParserParser, FragmentedHeadAfterGet) {
    using server::http::HttpMethod;
    std::vector<HttpMethod> methods;
    auto parser = server::CreateTestParser([&methods](std::shared_ptr<server::http::HttpRequest>&& request) {
        methods.push_back(request->GetMethod());
    });

    ASSERT_TRUE(parser->Parse(kHttpRequestSmall));
    ASSERT_TRUE(parser->Parse("HEAD /he"));
    EXPECT_FALSE(parser->Parse("llo HTTP/X\r\n\r\n"));
    EXPECT_EQ(methods, (std::vector<HttpMethod>{HttpMethod::kGet, HttpMethod::kHead}));
}

UTEST(HttpRequestParserParser, HeadBeforeInvalidSeparator) {
    auto method = server::http::HttpMethod::kUnknown;
    auto parser = server::CreateTestParser([&method](std::shared_ptr<server::http::HttpRequest>&& request) {
        method = request->GetMethod();
    });

    ASSERT_TRUE(parser->Parse("HE"));
    EXPECT_FALSE(parser->Parse("AD! / HTTP/1.1\r\n\r\n"));
    EXPECT_EQ(method, server::http::HttpMethod::kHead);
}

UTEST(HttpRequestParserParser, OriginUrl) {
    bool parsed = false;
    auto parser = server::CreateTestParser([&parsed](std::shared_ptr<server::http::HttpRequest>&& request) {
        parsed = true;

        EXPECT_EQ(request->GetMethod(), server::http::HttpMethod::kGet);

        EXPECT_EQ(request->GetUrl(), "/foo/bar?query1=value1&query2=value2");
        EXPECT_EQ(request->GetRequestPath(), "/foo/bar");
        EXPECT_EQ(request->ArgCount(), 2);
        EXPECT_EQ(request->GetArg("query1"), "value1");
        EXPECT_EQ(request->GetArg("query2"), "value2");
    });

    parser->Parse(kHttpRequestOriginUrl);
    EXPECT_EQ(parsed, true);
}

UTEST(HttpRequestParserParser, GetRequestPath) {
    bool parsed = false;
    auto parser = server::CreateTestParser([&parsed](std::shared_ptr<server::http::HttpRequest>&& request) {
        parsed = true;

        EXPECT_EQ(request->GetMethod(), server::http::HttpMethod::kGet);

        EXPECT_EQ(request->GetUrl(), "http://www.example.org/foo/bar?query1=value1&query2=value2");
        EXPECT_EQ(request->GetRequestPath(), "/foo/bar");
        EXPECT_EQ(request->ArgCount(), 2);
        EXPECT_EQ(request->GetArg("query1"), "value1");
        EXPECT_EQ(request->GetArg("query2"), "value2");
    });

    parser->Parse(kFullHttpRequestOriginUrl);
    EXPECT_EQ(parsed, true);
}

UTEST(HttpRequestParserParser, AbsoluteUrl) {
    bool parsed = false;
    auto parser = server::CreateTestParser([&parsed](std::shared_ptr<server::http::HttpRequest>&& request) {
        parsed = true;

        EXPECT_EQ(request->GetMethod(), server::http::HttpMethod::kGet);

        EXPECT_EQ(request->GetUrl(), "http://www.example.org/pub/WWW/TheProject.html");
        EXPECT_EQ(request->GetRequestPath(), "/pub/WWW/TheProject.html");
    });

    parser->Parse(kHttpRequestAbsoluteUrl);
    EXPECT_EQ(parsed, true);
}

UTEST(HttpRequestParserParser, HeadersSimple) {
    bool parsed = false;
    auto parser = server::CreateTestParser([&parsed](std::shared_ptr<server::http::HttpRequest>&& request) {
        parsed = true;

        EXPECT_EQ(request->GetMethod(), server::http::HttpMethod::kGet);

        EXPECT_EQ(request->HeaderCount(), 2);
        EXPECT_EQ(request->HasHeader("host"), true);
        EXPECT_EQ(request->GetHeader("host"), "localhost:11235");

        EXPECT_EQ(request->HasHeader("user-agent"), true);
        EXPECT_EQ(request->GetHeader("user-agent"), "curl/7.58.0");

        EXPECT_THAT(request->TryGetHeader("host"), testing::Optional(testing::Eq("localhost:11235")));
        EXPECT_THAT(request->TryGetHeader(http::headers::kHost), testing::Optional(testing::Eq("localhost:11235")));
        EXPECT_FALSE(request->TryGetHeader("content-type"));
        EXPECT_FALSE(request->TryGetHeader(http::headers::kContentType));
    });

    parser->Parse(kHttpRequestHeadersSimple);
    EXPECT_EQ(parsed, true);
}

UTEST(HttpRequestParserParser, HeadersNoSpaces) {
    bool parsed = false;
    auto parser = server::CreateTestParser([&parsed](std::shared_ptr<server::http::HttpRequest>&& request) {
        parsed = true;

        EXPECT_EQ(request->GetMethod(), server::http::HttpMethod::kGet);

        EXPECT_EQ(request->HeaderCount(), 2);
        EXPECT_EQ(request->HasHeader("host"), true);
        EXPECT_EQ(request->GetHeader("host"), "localhost:11235");

        EXPECT_EQ(request->HasHeader("user-agent"), true);
        EXPECT_EQ(request->GetHeader("user-agent"), "curl/7.58.0");
    });

    parser->Parse(kHttpRequestHeadersNoSpaces);
    EXPECT_EQ(parsed, true);
}

UTEST(HttpRequestParserParser, HeadersCaseInsensitive) {
    bool parsed = false;
    auto parser = server::CreateTestParser([&parsed](std::shared_ptr<server::http::HttpRequest>&& request) {
        parsed = true;

        EXPECT_EQ(request->GetMethod(), server::http::HttpMethod::kGet);

        EXPECT_EQ(request->HeaderCount(), 2);
        EXPECT_EQ(request->HasHeader("host"), true);
        EXPECT_EQ(request->GetHeader("host"), "localhost:11235");

        EXPECT_EQ(request->HasHeader("user-agent"), true);
        EXPECT_EQ(request->GetHeader("user-agent"), "curl/7.58.0");

        EXPECT_THAT(request->TryGetHeader("HOST"), testing::Optional(testing::Eq("localhost:11235")));
        EXPECT_THAT(request->TryGetHeader(http::headers::kUserAgent), testing::Optional(testing::Eq("curl/7.58.0")));
    });

    parser->Parse(kHttpRequestHeadersCaseInsensitive);
    EXPECT_EQ(parsed, true);
}

UTEST(HttpRequestParserParser, HeaderValues) {
    bool parsed = false;
    auto parser = server::CreateTestParser([&parsed](std::shared_ptr<server::http::HttpRequest>&& request) {
        parsed = true;

        EXPECT_EQ(request->GetMethod(), server::http::HttpMethod::kGet);

        EXPECT_EQ(request->HeaderCount(), 2);
        EXPECT_EQ(request->HasHeader("host"), true);
        EXPECT_EQ(request->GetHeader("host"), "*\"@!%");

        EXPECT_EQ(request->HasHeader("user-agent"), true);
        EXPECT_EQ(request->GetHeader("user-agent"), "[-]{~},/");
    });

    parser->Parse(kHttpRequestHeaderValues);
    EXPECT_EQ(parsed, true);
}

UTEST(HttpRequestParserParser, BodySimple) {
    bool parsed = false;
    auto parser = server::CreateTestParser([&parsed](std::shared_ptr<server::http::HttpRequest>&& request) {
        parsed = true;

        EXPECT_EQ(request->GetMethod(), server::http::HttpMethod::kGet);

        EXPECT_EQ(request->RequestBody(), "body");
    });

    parser->Parse(kHttpRequestBodySimple);
    EXPECT_EQ(parsed, true);
}

UTEST(HttpRequestParserParser, IgnoresChunkedTrailers) {
    std::shared_ptr<server::http::HttpRequest> request;
    const auto parser = server::CreateTestParser([&request](auto parsed) { request = std::move(parsed); });

    ASSERT_TRUE(parser->Parse(
        "POST / HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n"
        "X-Example: original\r\nCookie: a=1\r\n\r\n"
        "4\r\nbody\r\n0\r\nX-Exam"
    ));
    ASSERT_TRUE(parser->Parse("ple: changed\r\nCookie: b="));
    ASSERT_TRUE(parser->Parse("2\r\nX-Extra: value\r\nX-Last: end\r\n\r\n"));

    ASSERT_TRUE(request);
    EXPECT_EQ(request->RequestBody(), "body");
    EXPECT_EQ(request->GetHeader("X-Example"), "original");
    EXPECT_FALSE(request->HasHeader("X-Extra"));
    EXPECT_FALSE(request->HasHeader("X-Last"));
    EXPECT_EQ(request->GetHeader("Cookie"), "a=1");
    EXPECT_EQ(request->GetCookie("a"), "1");
    EXPECT_FALSE(request->HasCookie("b"));

    request.reset();
    ASSERT_TRUE(parser->Parse("GET / HTTP/1.1\r\nHost: localhost\r\nX-Example: next\r\n\r\n"));
    ASSERT_TRUE(request);
    EXPECT_EQ(request->GetHeader("X-Example"), "next");
}

UTEST(HttpRequestParserParser, TrailerValuesCountTowardsHeaderSizeLimit) {
    constexpr std::size_t kMaxHeadersSize = 64 * 1024;
    std::shared_ptr<server::http::HttpRequest> request;
    const auto parser = server::CreateTestParser([&request](auto parsed) { request = std::move(parsed); });

    ASSERT_TRUE(parser->Parse(kChunkedRequestHead));
    EXPECT_FALSE(parser->Parse(fmt::format("0\r\nX-Extra: {}\r\n\r\n", std::string(kMaxHeadersSize, 'a'))));
    ASSERT_TRUE(request);
    EXPECT_EQ(request->GetHttpResponse().GetStatus(), server::http::HttpStatus::kRequestHeaderFieldsTooLarge);
}

UTEST(HttpRequestParserParser, TrailerNamesCountTowardsRequestSizeLimit) {
    constexpr std::size_t kMaxRequestSize = 1024 * 1024;
    constexpr std::size_t kTrailerNameSize = 1024;
    constexpr std::size_t kBodySize = kMaxRequestSize - kTrailerNameSize;
    std::shared_ptr<server::http::HttpRequest> request;
    const auto parser = server::CreateTestParser([&request](auto parsed) { request = std::move(parsed); });

    ASSERT_TRUE(parser->Parse(kChunkedRequestHead));
    ASSERT_TRUE(parser->Parse(fmt::format("{:x}\r\n", kBodySize)));
    ASSERT_TRUE(parser->Parse(std::string(kBodySize, 'a')));
    EXPECT_FALSE(parser->Parse(fmt::format("\r\n0\r\n{}: end\r\n\r\n", std::string(kTrailerNameSize, 'x'))));
    ASSERT_TRUE(request);
    EXPECT_EQ(request->GetHttpResponse().GetStatus(), server::http::HttpStatus::kPayloadTooLarge);
}

UTEST_DEATH(HttpRequestMultipartDeathTest, AccessRequiresParsing) {
    const auto request = ParsePostRequest(kMultipartContentType, kMultipartBody);
    ASSERT_TRUE(request);

    EXPECT_UINVARIANT_FAILURE(request->GetFormDataArg("greeting"));
    EXPECT_UINVARIANT_FAILURE(request->GetFormDataArgVector("greeting"));
    EXPECT_UINVARIANT_FAILURE(request->HasFormDataArg("greeting"));
    EXPECT_UINVARIANT_FAILURE(request->FormDataArgCount());
    EXPECT_UINVARIANT_FAILURE(request->FormDataArgNames());
}

UTEST(HttpRequestMultipart, RepeatedParsingPreservesReferences) {
    const auto request =
        server::http::HttpRequestBuilder{}
            .AddHeader("Content-Type", std::string{kMultipartContentType})
            .AddHeader("Content-Encoding", "Identity")
            .SetBody(std::string{kMultipartBody})
            .Build();
    request->ParseMultipartFormData();
    ASSERT_TRUE(request->HasFormDataArg("greeting"));
    const auto& field = request->GetFormDataArg("greeting");
    const auto& values = request->GetFormDataArgVector("greeting");
    ASSERT_EQ(field.value, "hello");
    EXPECT_EQ(field.value.data(), request->RequestBody().data() + kMultipartBody.find("hello"));

    request->ParseMultipartFormData();

    EXPECT_EQ(&request->GetFormDataArg("greeting"), &field);
    EXPECT_EQ(&request->GetFormDataArgVector("greeting"), &values);
    EXPECT_EQ(request->GetFormDataArgVector("greeting").size(), 1);
    EXPECT_EQ(request->FormDataArgCount(), 1);
    EXPECT_EQ(request->FormDataArgNames(), std::vector<std::string>{"greeting"});
}

UTEST_DEATH(HttpRequestMultipartDeathTest, ParsedMultipartBodyIsImmutable) {
    for (const auto body : {kMultipartBody, kEmptyMultipartBody, kMalformedMultipartBody}) {
        SCOPED_TRACE(body);
        const auto request = ParsePostRequest(kMultipartContentType, body);
        ASSERT_TRUE(request);
        request->ParseMultipartFormData();

        EXPECT_UINVARIANT_FAILURE(request->SetRequestBody("replacement"));
        EXPECT_UINVARIANT_FAILURE(request->ExtractRequestBody());
    }
}

UTEST(HttpRequestMultipart, NonMultipartBodyRemainsMutable) {
    const auto request = ParsePostRequest("text/plain", "hello");
    ASSERT_TRUE(request);
    request->ParseMultipartFormData();

    EXPECT_EQ(request->GetFormDataArg("greeting"), server::http::FormDataArg{});
    EXPECT_TRUE(request->GetFormDataArgVector("greeting").empty());
    EXPECT_FALSE(request->HasFormDataArg("greeting"));
    EXPECT_EQ(request->FormDataArgCount(), 0);
    EXPECT_TRUE(request->FormDataArgNames().empty());
    request->SetRequestBody("replacement");
    EXPECT_EQ(request->ExtractRequestBody(), "replacement");
}

UTEST(HttpRequestMultipart, MalformedBodyYieldsNoFields) {
    for (const auto body : {kMalformedMultipartBody, kTruncatedMultipartBody}) {
        SCOPED_TRACE(body);
        const auto request = ParsePostRequest(kMultipartContentType, body);
        ASSERT_TRUE(request);
        UEXPECT_NO_THROW(request->ParseMultipartFormData());

        EXPECT_FALSE(request->HasFormDataArg("greeting"));
        EXPECT_EQ(request->FormDataArgCount(), 0);
        EXPECT_TRUE(request->FormDataArgNames().empty());
        EXPECT_EQ(request->RequestBody(), body);
    }
}

// bad requests

namespace {

constexpr std::string_view kHttpRequestMethodWrongCase = "GeT / HTTP/1.1\r\n\r\n";

constexpr std::string_view kHttpRequestNoURL = "GET  HTTP/1.1\r\n\r\n";

constexpr std::string_view kHttpRequestAbsentCRLF = "GET / HTTP/1.1\r\n";

constexpr std::string_view kHttpRequestBodyContentLengthTooLong =
    "GET / HTTP/1.1\r\n"
    "Host: localhost:11235\r\nContent-Length: 5\r\n\r\n"
    "body";

}  // namespace

UTEST(HttpRequestParserParser, MethodWrongCase) {
    bool parsed = false;
    auto parser = server::CreateTestParser([&parsed](std::shared_ptr<server::http::HttpRequest>&& request) {
        parsed = true;

        EXPECT_EQ(request->GetMethod(), server::http::HttpMethod::kUnknown);
    });

    parser->Parse(kHttpRequestMethodWrongCase);
    EXPECT_EQ(parsed, true);
}

UTEST(HttpRequestParserParser, NoURL) {
    bool parsed = false;
    auto parser = server::CreateTestParser([&parsed](std::shared_ptr<server::http::HttpRequest>&& request) {
        parsed = true;

        EXPECT_EQ(request->GetMethod(), server::http::HttpMethod::kGet);
    });

    EXPECT_FALSE(parser->Parse(kHttpRequestNoURL));
    EXPECT_EQ(parsed, true);
}

UTEST(HttpRequestParserParser, AbsentCRLF) {
    bool parsed = false;
    auto parser = server::CreateTestParser([&parsed](std::shared_ptr<server::http::HttpRequest>&&) { parsed = true; });

    parser->Parse(kHttpRequestAbsentCRLF);
    EXPECT_EQ(parsed, false);
}

UTEST(HttpRequestParserParser, BodyContentLengthTooLong) {
    bool parsed = false;
    auto parser = server::CreateTestParser([&parsed](std::shared_ptr<server::http::HttpRequest>&&) { parsed = true; });

    parser->Parse(kHttpRequestBodyContentLengthTooLong);
    EXPECT_EQ(parsed, false);
}

UTEST(HttpRequestParserParser, UpgradeProbeTrailingSpaces) {
    bool parsed = false;
    auto parser = server::CreateTestParser([&parsed](std::shared_ptr<server::http::HttpRequest>&&) { parsed = true; });

    // CONNECT carries no Upgrade header, so the only "Upgrade:" token while
    // probing for a WebSocket upgrade is the trailing bytes, and those end with
    // spaces that run to the exact end of the buffer. Backed by a sized vector
    // (no terminating '\0') so a read past the end is observable under
    // sanitizers.
    constexpr std::string_view request = "CONNECT example.org:443 HTTP/1.1\r\nHost: example.org\r\n\r\nUpgrade:    ";
    const std::vector<char> buffer{request.begin(), request.end()};
    EXPECT_NO_THROW(parser->Parse(std::string_view{buffer.data(), buffer.size()}));
    EXPECT_EQ(parsed, true);
}

USERVER_NAMESPACE_END
