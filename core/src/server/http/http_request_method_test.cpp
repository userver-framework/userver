#include <userver/utest/utest.hpp>

#include <userver/server/http/http_request.hpp>

#include <server/http/http_request_parser.hpp>

#include "create_parser_test.hpp"

USERVER_NAMESPACE_BEGIN

namespace {
using HttpMethod = server::http::HttpMethod;

struct MethodsData {
    std::string method_query;
    HttpMethod method;
};

class HttpRequestMethods : public ::testing::TestWithParam<MethodsData> {};

std::string PrintMethodsDataTestName(const ::testing::TestParamInfo<MethodsData>& data) {
    std::string res = data.param.method_query;
    if (res.empty()) {
        res = "_empty_";
    }
    return res;
}

}  // namespace

INSTANTIATE_UTEST_SUITE_P(
    /**/,
    HttpRequestMethods,
    ::testing::Values(
        MethodsData{"DELETE", HttpMethod::kDelete},
        MethodsData{"GET", HttpMethod::kGet},
        MethodsData{"HEAD", HttpMethod::kHead},
        MethodsData{"POST", HttpMethod::kPost},
        MethodsData{"PUT", HttpMethod::kPut},
        MethodsData{"CONNECT", HttpMethod::kConnect},
        MethodsData{"PATCH", HttpMethod::kPatch},
        MethodsData{"OPTIONS", HttpMethod::kOptions},
        MethodsData{"TRACE", HttpMethod::kTrace},
        MethodsData{"GE", HttpMethod::kUnknown},
        MethodsData{"GETT", HttpMethod::kGet},  // llhttp recognizes GET before rejecting the next character.
        MethodsData{"get", HttpMethod::kUnknown},
        MethodsData{"", HttpMethod::kUnknown},
        MethodsData{"XXX", HttpMethod::kUnknown}
    ),
    PrintMethodsDataTestName
);

UTEST_P(HttpRequestMethods, Test) {
    const auto& param = GetParam();
    bool parsed = false;
    auto
        parser = server::CreateTestParser([&param, &parsed](std::shared_ptr<server::http::HttpRequest>&& http_request) {
            parsed = true;
            EXPECT_EQ(http_request->GetMethod(), param.method);
        });

    const std::string request = param.method_query + " / HTTP/1.1\r\n\r\n";

    parser->Parse(request);

    EXPECT_EQ(parsed, true);
}

USERVER_NAMESPACE_END
