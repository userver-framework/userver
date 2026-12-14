#include "http_server_logs.hpp"

#include <userver/utest/parameter_names.hpp>
#include <userver/utest/utest.hpp>

#include <fmt/format.h>

#include <string>
#include <string_view>

#include <userver/dynamic_config/storage_mock.hpp>
#include <userver/dynamic_config/value.hpp>
#include <userver/formats/json/serialize.hpp>
#include <userver/server/handlers/handler_config.hpp>
#include <userver/server/handlers/json_body_logging.hpp>
#include <userver/utils/log.hpp>

USERVER_NAMESPACE_BEGIN

namespace server::handlers::impl {
namespace {

TEST(HttpServerLogs, IndependentPoliciesAndLimits) {
    dynamic_config::DocsMap docs;
    docs.Set("USERVER_HTTP_SERVER_LOGS", formats::json::FromString(R"({
        "/echo": {
            "request_body_size_log_limit":100,
            "json_request_body_masking":{"paths":[["token"]]},
            "json_response_body_masking":{"list_mode":"whitelist","paths":[["token"]]}
        },
        "handler-override": {
            "request_body_size_log_limit":100,
            "response_body_size_log_limit":100,
            "json_request_body_masking":{"paths":[["id"]]},
            "json_response_body_masking":{"list_mode":"whitelist","paths":[["id"]]}
        },
        "limit-only-override": {
            "request_body_size_log_limit":1
        },
        "/unconfigured": {}
    })"));
    dynamic_config::StorageMock storage{{kHttpServerLogs, kHttpServerLogs.Parse(docs)}};
    const auto snapshot = storage.GetSnapshot();
    HandlerConfig config;
    config.path = "/echo";
    config.request_body_size_log_limit = 1;
    config.response_data_size_log_limit = 100;
    const std::string body = R"({"id":1,"token":2})";
    EXPECT_EQ(MaskJsonRequestBodyForLogging(body, snapshot, config), R"({"id":1,"token":"..."})");
    EXPECT_EQ(MaskJsonResponseBodyForLogging(body, snapshot, config), R"({"id":"...","token":2})");
    EXPECT_EQ(MaskJsonRequestBodyForLogging(std::string{body}, snapshot, config), R"({"id":1,"token":"..."})");
    EXPECT_EQ(MaskJsonResponseBodyForLogging(std::string{body}, snapshot, config), R"({"id":"...","token":2})");

    constexpr std::string_view kHandlerName{"handler-override"};
    constexpr JsonBodyLoggingOptions kOptions{.handler_name_override = kHandlerName};
    EXPECT_EQ(MaskJsonRequestBodyForLogging(body, snapshot, config, kOptions), R"({"id":"...","token":2})");
    EXPECT_EQ(MaskJsonResponseBodyForLogging(body, snapshot, config, kOptions), R"({"id":1,"token":"..."})");
    EXPECT_EQ(
        MaskJsonRequestBodyForLogging(std::string{body}, snapshot, config, kOptions),
        R"({"id":"...","token":2})"
    );
    EXPECT_EQ(
        MaskJsonResponseBodyForLogging(std::string{body}, snapshot, config, kOptions),
        R"({"id":1,"token":"..."})"
    );
    EXPECT_EQ(
        MaskJsonRequestBodyForLogging(body, snapshot, config, {.handler_name_override = "missing-handler"}),
        body
    );
    EXPECT_EQ(
        MaskJsonRequestBodyForLogging(body, snapshot, config, {.handler_name_override = "limit-only-override"}),
        body
    );

    config.response_data_size_log_limit = 1;
    EXPECT_EQ(MaskJsonResponseBodyForLogging(body, snapshot, config), ".");
    for (const auto* path : {"/missing", "/unconfigured"}) {
        config.path = path;
        EXPECT_EQ(MaskJsonRequestBodyForLogging(body, snapshot, config), body);
        EXPECT_EQ(MaskJsonResponseBodyForLogging(body, snapshot, config), body);
        EXPECT_EQ(MaskJsonRequestBodyForLogging(std::string{body}, snapshot, config), body);
        EXPECT_EQ(MaskJsonResponseBodyForLogging(std::string{body}, snapshot, config), body);
    }
}

using formats::json::MaskingListMode;
using formats::json::MaskingRules;

HandlerConfig MakeConfig() {
    HandlerConfig config;
    config.path = "/echo";
    config.request_body_size_log_limit = 1000;
    config.response_data_size_log_limit = 1000;
    return config;
}

dynamic_config::StorageMock MakeStorage(std::string_view json) {
    dynamic_config::DocsMap docs;
    docs.Set("USERVER_HTTP_SERVER_LOGS", formats::json::FromString(json));
    return dynamic_config::StorageMock{{kHttpServerLogs, kHttpServerLogs.Parse(docs)}};
}

struct ModeCase final {
    std::string test_name;
    MaskingRules static_rules;
    std::string_view dynamic_policy;
    std::size_t limit;
    std::string expected;
};

using HttpServerLogsModes = ::testing::TestWithParam<ModeCase>;

TEST_P(HttpServerLogsModes, CombinesModesBeforeLimiting) {
    const auto body = fmt::format(R"({{"user":{{"id":"{}"}},"token":2,"drop":3}})", std::string(200, 's'));
    const auto& test_case = GetParam();
    auto config = MakeConfig();
    config.json_request_body_masking = test_case.static_rules;
    config.request_body_size_log_limit = test_case.limit;
    const auto storage =
        MakeStorage(fmt::format(R"({{"/echo":{{"json_request_body_masking":{}}}}})", test_case.dynamic_policy));

    EXPECT_EQ(MaskJsonRequestBodyForLogging(body, storage.GetSnapshot(), config), test_case.expected);
}

INSTANTIATE_TEST_SUITE_P(
    /* no prefix */,
    HttpServerLogsModes,
    ::testing::Values(
        ModeCase{
            "SeparateBlacklistPaths",
            MaskingRules{{{"user"}}},
            R"({"paths":[["token"]]})",
            1000,
            R"({"user":"{...}","token":"...","drop":3})"
        },
        ModeCase{
            "DisjointWhitelists",
            MaskingRules{{{"user", "id"}}, {.mode = MaskingListMode::kWhitelist}},
            R"({"list_mode":"whitelist","paths":[["token"]]})",
            64,
            R"({"user":"{...}","token":"...","drop":"..."})"
        },
        ModeCase{
            "OverlappingWhitelists",
            MaskingRules{{{"user", "id"}}, {.mode = MaskingListMode::kWhitelist}},
            R"({"list_mode":"whitelist","paths":[["user","id"],["token"]]})",
            1000,
            fmt::format(R"({{"user":{{"id":"{}"}},"token":"...","drop":"..."}})", std::string(200, 's'))
        },
        // The dynamic whitelist narrows the static wildcard permissions.
        ModeCase{
            "NarrowStaticWildcard",
            MaskingRules{{{"*"}}, {.mode = MaskingListMode::kWhitelist}},
            R"({"list_mode":"whitelist","paths":[["user","missing"]]})",
            1000,
            R"({"user":{"id":"..."},"token":"...","drop":"..."})"
        },
        ModeCase{
            "DynamicWhitelistFirst",
            MaskingRules{{{"user"}}},
            R"({"list_mode":"whitelist","paths":[["user","id"]]})",
            64,
            R"({"user":"{...}","token":"...","drop":"..."})"
        },
        ModeCase{
            "StaticWhitelistFirst",
            MaskingRules{{{"user", "id"}}, {.mode = MaskingListMode::kWhitelist}},
            R"({"paths":[["user"]]})",
            64,
            R"({"user":"{...}","token":"...","drop":"..."})"
        }
    ),
    utest::PrintTestName{}
);

struct WildcardCase final {
    std::string test_name;
    MaskingRules static_rules;
    std::string_view dynamic_policy;
    std::string_view expected;
};

using HttpServerLogsWildcards = ::testing::TestWithParam<WildcardCase>;

TEST_P(HttpServerLogsWildcards, PreservesEachBlacklistWildcardPrecedence) {
    const std::string body = R"({"users":{"alice":{"token":1,"id":2,"name":3},"bob":{"token":4,"id":5}}})";
    const auto& test_case = GetParam();
    auto config = MakeConfig();
    config.json_request_body_masking = test_case.static_rules;
    const auto storage =
        MakeStorage(fmt::format(R"({{"/echo":{{"json_request_body_masking":{}}}}})", test_case.dynamic_policy));

    EXPECT_EQ(MaskJsonRequestBodyForLogging(body, storage.GetSnapshot(), config), test_case.expected);
}

INSTANTIATE_TEST_SUITE_P(
    /* no prefix */,
    HttpServerLogsWildcards,
    ::testing::Values(
        WildcardCase{
            "StaticWildcard",
            MaskingRules{{{"users", "*", "token"}}},
            R"({"paths":[["users","alice","id"]]})",
            R"({"users":{"alice":{"token":"...","id":"...","name":3},"bob":{"token":"...","id":5}}})"
        },
        // The static exact branch suppresses its own wildcard for Alice, leaving her token visible.
        WildcardCase{
            "StaticExactMatch",
            MaskingRules{{{"users", "*", "token"}, {"users", "alice", "name"}}},
            R"({"paths":[["users","*","id"]]})",
            R"({"users":{"alice":{"token":1,"id":"...","name":"..."},"bob":{"token":"...","id":"..."}}})"
        }
    ),
    utest::PrintTestName{}
);

struct StubCase final {
    std::string test_name;
    std::string_view dynamic_policy;
    std::string_view stub;
};

using HttpServerLogsStubs = ::testing::TestWithParam<StubCase>;

TEST_P(HttpServerLogsStubs, SelectsDynamicStubOrStaticFallback) {
    const auto& test_case = GetParam();
    auto config = MakeConfig();
    config.json_request_body_masking = MaskingRules{{{"a"}}, {.stub = "STATIC"}};

    const auto storage =
        MakeStorage(fmt::format(R"({{"/echo":{{"json_request_body_masking":{}}}}})", test_case.dynamic_policy));

    EXPECT_EQ(
        MaskJsonRequestBodyForLogging(std::string{R"({"a":1,"b":2})"}, storage.GetSnapshot(), config),
        fmt::format(R"({{"a":"{}","b":"{}"}})", test_case.stub, test_case.stub)
    );
}

INSTANTIATE_TEST_SUITE_P(
    /* no prefix */,
    HttpServerLogsStubs,
    ::testing::Values(
        StubCase{"StaticFallback", R"({"paths":[["b"]]})", "STATIC"},
        StubCase{"OverrideWithDefaultStub", R"({"paths":[["b"]],"stub":"..."})", "..."},
        StubCase{"DynamicStub", R"({"list_mode":"whitelist","paths":[["a"]],"stub":"DYNAMIC"})", "DYNAMIC"},
        StubCase{"EmptyDynamicStub", R"({"list_mode":"whitelist","paths":[["a"]],"stub":""})", ""}
    ),
    utest::PrintTestName{}
);

struct SuffixCase final {
    std::string test_name;
    std::string body;
    std::size_t limit;
    std::string_view expected;
};

using HttpServerLogsSuffixes = ::testing::TestWithParam<SuffixCase>;

TEST_P(HttpServerLogsSuffixes, FormatsMaskingOutcomeWithinLimit) {
    const auto& test_case = GetParam();
    const auto storage = MakeStorage("{}");
    auto config = MakeConfig();
    config.json_request_body_masking = MaskingRules{{{"a"}}};
    config.request_body_size_log_limit = test_case.limit;

    EXPECT_EQ(MaskJsonRequestBodyForLogging(test_case.body, storage.GetSnapshot(), config), test_case.expected);
}

INSTANTIATE_TEST_SUITE_P(
    /* no prefix */,
    HttpServerLogsSuffixes,
    ::testing::Values(
        SuffixCase{"EmptyBody", "", 100, ""},
        SuffixCase{"ZeroLimit", "invalid", 0, ""},
        SuffixCase{"CompleteBody", R"({"a":"SECRET"})", 100, R"({"a":"..."})"},
        SuffixCase{"TruncatedInsideLimit", R"({"a":"SECRET"})", 1, "."},
        SuffixCase{"ParseErrorFits", R"({"a":INVALID})", 100, R"({"a"...(JSON parsing error, total 13 bytes))"},
        SuffixCase{"ParseErrorInsideLimit", R"({"a":INVALID})", 40, "{...(JSON parsing error, total 13 bytes)"}
    ),
    utest::PrintTestName{}
);

TEST(HttpServerLogs, FinalLimiterPreservesOriginalSizeAfterUtf8PrefixTrimming) {
    constexpr std::size_t kLimit = 65;
    const std::string_view text =
        "€€€€€€€€€€€€€€€€€€€€"
        "€€€€€€€€€€€€€€€€€€€€";
    const auto body = fmt::format(R"({{"secret":"SECRET","text":"{}"}})", text);
    auto config = MakeConfig();
    config.json_request_body_masking = MaskingRules{{{"secret"}}};
    config.request_body_size_log_limit = kLimit;

    const auto storage = MakeStorage("{}");
    const auto result = MaskJsonRequestBodyForLogging(body, storage.GetSnapshot(), config);

    // Reserving the suffix leaves 34 prefix bytes, cutting the fourth three-byte code point.
    EXPECT_EQ(result, fmt::format("{}...(truncated, total {} bytes)", R"({"secret":"...","text":"€€€)", body.size()));
    EXPECT_LE(result.size(), kLimit);
    EXPECT_EQ(utils::log::ToLimitedUtf8(result, kLimit), result);
}

TEST(HttpServerLogs, ParseErrorReportsMaskedPrefixAndOriginalSize) {
    const std::string body = R"({"private":1,"secret":"SECRET","text":INVALID})";
    auto config = MakeConfig();
    config.json_request_body_masking = MaskingRules{{{"secret"}, {"text"}}, {.mode = MaskingListMode::kWhitelist}};
    const auto storage = MakeStorage(R"({"/echo":{"json_request_body_masking":{"paths":[["secret"]]}}})");

    const auto result = MaskJsonRequestBodyForLogging(body, storage.GetSnapshot(), config);

    EXPECT_EQ(
        result,
        fmt::format(
            "{}...(JSON parsing error, total {} bytes)",
            R"({"private":"...","secret":"...","text")",
            body.size()
        )
    );
}

}  // namespace
}  // namespace server::handlers::impl

USERVER_NAMESPACE_END
