#include <userver/formats/json/masking.hpp>

#include <cstddef>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <userver/formats/json/serialize.hpp>
#include <userver/utest/parameter_names.hpp>
#include <userver/utils/text_light.hpp>

USERVER_NAMESPACE_BEGIN

namespace formats::json {
namespace {

constexpr auto kUnlimited = std::numeric_limits<std::size_t>::max();

struct PathCase final {
    std::string test_name;
    std::string input;
    std::vector<MaskingPath> paths;
    std::string blacklist;
    std::string whitelist;
};

class JsonMaskingPaths : public ::testing::TestWithParam<PathCase> {};

TEST_P(JsonMaskingPaths, ListModes) {
    const auto& test = GetParam();
    for (const auto mode : {MaskingListMode::kBlacklist, MaskingListMode::kWhitelist}) {
        SCOPED_TRACE(mode == MaskingListMode::kBlacklist ? "blacklist" : "whitelist");
        const auto& expected = mode == MaskingListMode::kBlacklist ? test.blacklist : test.whitelist;

        const auto result = MaskJson(test.input, MaskingRules{test.paths, {.mode = mode}}, kUnlimited);

        EXPECT_EQ(result.status, MaskingStatus::kSuccess);
        EXPECT_EQ(result.text, expected);
    }
}

INSTANTIATE_TEST_SUITE_P(
    Paths,
    JsonMaskingPaths,
    ::testing::Values(
        PathCase{"empty_paths", R"({"a":1})", {}, R"({"a":1})", R"("{...}")"},
        PathCase{"root_path", R"({"a":1})", {{}}, R"("{...}")", R"({"a":1})"},
        PathCase{"ancestor_first", R"({"a":{"b":1}})", {{"a"}, {"a", "b"}}, R"({"a":"{...}"})", R"({"a":{"b":1}})"},
        PathCase{"ancestor_last", R"({"a":{"b":1}})", {{"a", "b"}, {"a"}}, R"({"a":"{...}"})", R"({"a":{"b":1}})"},
        PathCase{
            "exact_over_wildcard",
            R"({"a":{"x":1,"y":2},"b":{"x":3}})",
            {{"*", "x"}, {"a", "y"}},
            R"({"a":{"x":1,"y":"..."},"b":{"x":"..."}})",
            R"({"a":{"x":"...","y":2},"b":{"x":3}})"
        },
        PathCase{
            "no_wildcard_retry",
            // An exact child suppresses wildcard fallback even when the remaining path does not match.
            R"({"a":{"x":1},"b":{"x":2}})",
            {{"*", "x"}, {"a", "missing", "x"}},
            R"({"a":{"x":1},"b":{"x":"..."}})",
            R"({"a":{"x":"..."},"b":{"x":2}})"
        },
        PathCase{
            "nested_arrays",
            R"([1,[{"user":{"id":2,"token":3}}]])",
            {{"user", "id"}},
            R"([1,[{"user":{"id":"...","token":3}}]])",
            R"(["...",[{"user":{"id":2,"token":"..."}}]])"
        },
        PathCase{
            "selected_subtree",
            R"({"user":{"id":1},"other":[1]})",
            {{"user"}},
            R"({"user":"{...}","other":[1]})",
            R"({"user":{"id":1},"other":"[...]"})"
        },
        PathCase{"incomplete_path", R"({"user":42})", {{"user", "id"}}, R"({"user":42})", R"({"user":"..."})"}
    ),
    utest::PrintTestName{}
);

TEST(JsonMaskingValues, SelectedValues) {
    const MaskingRules rules{{{}}};
    for (const auto* input : {"null", "true", "false", "1", "-2.3e5", R"("secret")"}) {
        SCOPED_TRACE(input);
        EXPECT_EQ(MaskJson(input, rules, kUnlimited).text, R"("...")");
    }

    EXPECT_EQ(MaskJson("{}", rules, kUnlimited).text, R"("{...}")");
    EXPECT_EQ(MaskJson("[]", rules, kUnlimited).text, R"("[...]")");
}

TEST(JsonMaskingValues, LiteralAndDuplicateKeys) {
    const MaskingRules rules{{{"user.token"}, {std::string{"a\0b", 3}}, {"token"}}};

    const auto
        result = MaskJson(R"({"user.token":1,"user":{"token":2},"a\u0000b":3,"token":4,"token":5})", rules, kUnlimited);

    EXPECT_EQ(result.status, MaskingStatus::kSuccess);
    EXPECT_EQ(result.text, R"({"user.token":"...","user":{"token":2},"a\u0000b":"...","token":"...","token":"..."})");
}

TEST(JsonMaskingValues, PipelineKeepsOriginalTypes) {
    const MaskingRules first{{{"obj"}, {"arr"}}};
    const MaskingRules last{{{"*"}}, {.stub = "X"}};
    const auto result = MaskJson(R"({"obj":{},"arr":[],"literal":"{X}"})", first, last, kUnlimited);

    EXPECT_EQ(result.status, MaskingStatus::kSuccess);
    EXPECT_EQ(result.text, R"({"obj":"{X}","arr":"[X]","literal":"X"})");
}

TEST(JsonMaskingRules, OwnsStub) {
    std::string source = "OWNED";
    const MaskingRules rules{{{"token"}}, {.stub = source}};
    source.clear();

    EXPECT_EQ(MaskJson(R"({"token":1})", rules, kUnlimited).text, R"({"token":"OWNED"})");
}

TEST(JsonMaskingRules, RvaluesKeepSourceUsable) {
    MaskingRules original{{{"token"}}};
    auto constructed = std::move(original);
    MaskingRules assigned;
    assigned = std::move(constructed);

    for (const auto* rules : {&original, &constructed, &assigned}) {
        EXPECT_EQ(MaskJson(R"({"token":"SECRET"})", *rules, kUnlimited).text, R"({"token":"..."})");
    }
}

TEST(JsonMaskingRules, InvalidStubUtf8) {
    try {
        const MaskingRules rules{{}, {.stub = "SECRET\xff"}};
        FAIL() << "Invalid stub UTF-8 accepted";
    } catch (const std::invalid_argument& ex) {
        EXPECT_EQ(std::string_view{ex.what()}.find("SECRET"), std::string_view::npos);
    }
}

struct BudgetCase final {
    std::string test_name;
    std::string input;
    MaskingRules rules;
    std::string expected;
};

class JsonMaskingBudget : public ::testing::TestWithParam<BudgetCase> {};

TEST_P(JsonMaskingBudget, Utf8Prefixes) {
    const auto& test = GetParam();
    for (std::size_t limit = 0; limit <= test.expected.size() + 1; ++limit) {
        SCOPED_TRACE(limit);
        auto prefix = test.expected.substr(0, limit);
        utils::text::utf8::TrimTruncatedEnding(prefix);

        const auto result = MaskJson(test.input, MaskingRules{}, test.rules, limit);

        EXPECT_EQ(result.text, prefix);
        EXPECT_EQ(
            result.status,
            limit <= test.expected.size() ? MaskingStatus::kLimitReached : MaskingStatus::kSuccess
        );
    }
}

INSTANTIATE_TEST_SUITE_P(
    Budgets,
    JsonMaskingBudget,
    ::testing::Values(
        BudgetCase{
            "copied_scalars",
            "[null,true,false,18446744073709551616,-0,1.2300,1e+100]",
            MaskingRules{},
            "[null,true,false,18446744073709551616,-0,1.2300,1e+100]"
        },
        BudgetCase{
            "escaped_values_and_unicode_keys",
            R"( { "\u00a2\u20ac\ud83d\ude42" : "\u0000\n\t\\\"\b\f\r\u00a2\u20ac\ud83d\ude42" } )",
            MaskingRules{},
            R"({"¢€🙂":"\u0000\n\t\\\"\b\f\r¢€🙂"})"
        },
        BudgetCase{
            "escaped_wrapped_stubs",
            R"({"a":1,"b":{},"c":[]})",
            MaskingRules{{{"*"}}, {.stub = std::string{"a\"\\\n\0", 5}.append("¢€🙂")}},
            R"({"a":"a\"\\\n\u0000¢€🙂","b":"{a\"\\\n\u0000¢€🙂}","c":"[a\"\\\n\u0000¢€🙂]"})"
        },
        BudgetCase{
            "empty_stub",
            R"({"a":1,"b":{},"c":[]})",
            MaskingRules{{{"*"}}, {.stub = ""}},
            R"({"a":"","b":"{}","c":"[]"})"
        }
    ),
    utest::PrintTestName{}
);

struct ParseErrorCase final {
    std::string test_name;
    std::string input;
    std::string_view expected;
};

using JsonMaskingParseErrors = ::testing::TestWithParam<ParseErrorCase>;

TEST_P(JsonMaskingParseErrors, PreserveEmittedOutput) {
    const auto& test = GetParam();
    const MaskingRules rules{{{"token"}}};

    const auto result = MaskJson(test.input, rules, kUnlimited);

    EXPECT_EQ(result.status, MaskingStatus::kParseError);
    EXPECT_EQ(result.text, test.expected);
}

INSTANTIATE_TEST_SUITE_P(
    /* no prefix */,
    JsonMaskingParseErrors,
    ::testing::Values(
        ParseErrorCase{"empty_input", {}, {}},
        ParseErrorCase{"missing_value", R"({"token":})", R"({"token")"},
        ParseErrorCase{"trailing_comma", "[1,]", "[1"},
        ParseErrorCase{"trailing_document", "{} {}", "{}"},
        ParseErrorCase{"embedded_nul", std::string{"{}\0SECRET", 10}, "{}"},
        ParseErrorCase{
            "invalid_utf8",
            std::string{"{\"token\":\"SECRET\",\"text\":\"\xff\"}"},
            R"({"token":"...","text")"
        }
    ),
    utest::PrintTestName{}
);

TEST(JsonMaskingErrors, PipelineValidatesSuppressedSubtreesUntilLimit) {
    const std::string long_key(300, 'x');
    const auto body = fmt::format(R"({{"hidden":{{"{}":invalid}}}})", long_key);
    const MaskingRules last{{{"hidden"}}};
    const MaskingRules first{{{"hidden", long_key}}};
    const std::string prefix = R"({"hidden":"{...}")";

    const auto invalid = MaskJson(body, first, last, kUnlimited);
    EXPECT_EQ(invalid.status, MaskingStatus::kParseError);
    EXPECT_EQ(invalid.text, prefix);

    const auto limited = MaskJson(body, first, last, prefix.size());
    EXPECT_EQ(limited.status, MaskingStatus::kLimitReached);
    EXPECT_EQ(limited.text, prefix);
}

TEST(JsonMaskingErrors, LimitStopsBeforeInvalidTail) {
    const MaskingRules rules{{{"token"}}};
    const auto result = MaskJson(R"({"token":"SECRET", invalid})", rules, 14);
    const auto skipped = MaskJson("invalid", rules, 0);

    EXPECT_EQ(result.status, MaskingStatus::kLimitReached);
    EXPECT_EQ(result.text, R"({"token":"...")");
    EXPECT_EQ(skipped.status, MaskingStatus::kLimitReached);
    EXPECT_TRUE(skipped.text.empty());
}

TEST(JsonMaskingErrors, RepeatedMaskingAfterUtf8Truncation) {
    // The hook cuts a UTF-8 code point; the next masking call receives incomplete JSON.
    const std::string_view prefix = R"({"token":"...","text":"¢)";
    const auto first = MaskJson(R"({"token":"SECRET","text":"¢€🙂"})", MaskingRules{{{"token"}}}, prefix.size() + 1);

    ASSERT_EQ(first.status, MaskingStatus::kLimitReached);
    ASSERT_EQ(first.text, prefix);

    const auto second = MaskJson(first.text, MaskingRules{{{"token"}}, {.stub = "HIDDEN"}}, kUnlimited);

    EXPECT_EQ(second.status, MaskingStatus::kParseError);
    EXPECT_EQ(second.text, R"({"token":"HIDDEN","text")");
}

TEST(JsonMaskingErrors, DepthLimitIncludesMaskedSubtrees) {
    const auto
        input = fmt::format("{}0{}", std::string(kDepthParseLimit + 1, '['), std::string(kDepthParseLimit + 1, ']'));

    const auto unmasked = MaskJson(input, MaskingRules{}, kUnlimited);
    const auto masked = MaskJson(input, MaskingRules{{{}}}, kUnlimited);

    EXPECT_EQ(unmasked.status, MaskingStatus::kParseError);
    EXPECT_EQ(unmasked.text, std::string(kDepthParseLimit, '['));
    EXPECT_EQ(masked.status, MaskingStatus::kParseError);
    EXPECT_EQ(masked.text, R"("[...]")");
}

}  // namespace
}  // namespace formats::json

USERVER_NAMESPACE_END
