#include "auth_checker_apikey.hpp"

#include <memory>
#include <string>
#include <string_view>

#include <userver/formats/json/serialize.hpp>
#include <userver/formats/yaml/serialize.hpp>
#include <userver/http/common_headers.hpp>
#include <userver/server/handlers/auth/auth_checker_base.hpp>
#include <userver/server/handlers/auth/auth_checker_settings.hpp>
#include <userver/server/handlers/auth/handler_auth_config.hpp>
#include <userver/server/http/http_method.hpp>
#include <userver/server/http/http_request.hpp>
#include <userver/server/http/http_request_builder.hpp>
#include <userver/server/request/request_context.hpp>
#include <userver/utest/utest.hpp>
#include <userver/yaml_config/yaml_config.hpp>

USERVER_NAMESPACE_BEGIN

namespace server::handlers::auth::apikey {

namespace {

constexpr std::string_view kApiKeysSecdist = R"({"apikeys": {"read_keys": ["read-key"], "head_keys": ["head-key"]}})";

// A handler with `method: GET` also answers HEAD, and such a config has no HEAD entry of its own.
constexpr std::string_view kGetOnlyAuthConfig = R"(
type: apikey
apikey_type_by_method:
  GET: read_keys
)";

constexpr std::string_view kExplicitHeadAuthConfig = R"(
type: apikey
apikey_type_by_method:
  GET: read_keys
  HEAD: head_keys
)";

class AuthCheckerApiKeyTest : public ::testing::Test {
protected:
    AuthCheckerApiKey MakeChecker(std::string_view auth_config) const {
        return AuthCheckerApiKey{
            HandlerAuthConfig{yaml_config::YamlConfig(formats::yaml::FromString(std::string{auth_config}), {})},
            settings_
        };
    }

    static std::shared_ptr<http::HttpRequest> MakeRequest(http::HttpMethod method) {
        return http::HttpRequestBuilder{}.SetMethod(method).Build();
    }

    static std::shared_ptr<http::HttpRequest> MakeRequest(http::HttpMethod method, std::string api_key) {
        return http::HttpRequestBuilder{}
            .SetMethod(method)
            .AddHeader(std::string{USERVER_NAMESPACE::http::headers::kApiKey}, std::move(api_key))
            .Build();
    }

    const AuthCheckerSettings settings_{formats::json::FromString(std::string{kApiKeysSecdist})};
};

UTEST_F(AuthCheckerApiKeyTest, HeadRequestWithoutApiKeyIsRejected) {
    const auto checker = MakeChecker(kGetOnlyAuthConfig);
    const auto request = MakeRequest(http::HttpMethod::kHead);
    request::RequestContext context;

    EXPECT_EQ(checker.CheckAuth(*request, context).status, AuthCheckResult::Status::kTokenNotFound);
}

UTEST_F(AuthCheckerApiKeyTest, HeadRequestWithGetApiKeyIsAllowed) {
    const auto checker = MakeChecker(kGetOnlyAuthConfig);
    const auto request = MakeRequest(http::HttpMethod::kHead, "read-key");
    request::RequestContext context;

    EXPECT_EQ(checker.CheckAuth(*request, context).status, AuthCheckResult::Status::kOk);
}

UTEST_F(AuthCheckerApiKeyTest, ExplicitHeadApiKeyTypeTakesPrecedenceOverGet) {
    const auto checker = MakeChecker(kExplicitHeadAuthConfig);
    const auto request = MakeRequest(http::HttpMethod::kHead, "read-key");
    request::RequestContext context;

    EXPECT_EQ(checker.CheckAuth(*request, context).status, AuthCheckResult::Status::kForbidden);
}

}  // namespace

}  // namespace server::handlers::auth::apikey

USERVER_NAMESPACE_END
