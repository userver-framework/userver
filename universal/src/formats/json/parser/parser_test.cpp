#include <userver/utest/assert_macros.hpp>

#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <userver/compiler/demangle.hpp>
#include <userver/formats/json/impl/simdjson_parsing_scope.hpp>
#include <userver/formats/json/parser/parser.hpp>
#include <userver/formats/json/serialize.hpp>
#include <userver/utils/assert.hpp>

// NOLINTNEXTLINE(cppcoreguidelines-macro-usage)
#define EXPECT_THROW_TEXT(code, exception_type, exc_text) UEXPECT_THROW_MSG(code, exception_type, exc_text)

USERVER_NAMESPACE_BEGIN

using formats::json::impl::ParsingBackend;
namespace fjp = formats::json::parser;

TEST(JsonStringParser, ErrorPathSurvivesCopyAndMove) {
    static constexpr std::string_view kPath = "user.description':with quotes";
    const auto error = [] {
        const fjp::ParseError original(12345, kPath, "invalid field");
        auto copy = original;
        return fjp::ParseError(std::move(copy));
    }();

    EXPECT_EQ(error.GetPath(), kPath);
}

TEST(JsonStringParser, RootErrorHasSlashPath) {
    const fjp::ParseError error(0, "", "invalid document");
    EXPECT_EQ(error.GetPath(), "/");
    EXPECT_EQ(error.GetMessage(), "Parse error at pos 0, path '': invalid document");
}

TEST(JsonStringParser, Int64) {
    const std::string input{"12345"};

    int64_t result{0};
    fjp::Int64Parser int_parser;
    fjp::SubscriberSink<int64_t> sink(result);
    int_parser.Subscribe(sink);
    int_parser.Reset();

    fjp::ParserState state;
    state.PushParser(int_parser);
    state.ProcessInput(input);

    EXPECT_EQ(result, 12345);

    EXPECT_EQ((fjp::ParseToType<int, fjp::IntParser>("3.0")), 3);

    EXPECT_EQ((fjp::ParseToType<int, fjp::IntParser>("0.0")), 0);
    EXPECT_EQ((fjp::ParseToType<int, fjp::IntParser>("0")), 0);

    EXPECT_EQ((fjp::ParseToType<int, fjp::IntParser>("-3.0")), -3);
    EXPECT_EQ((fjp::ParseToType<int, fjp::IntParser>("-3")), -3);
    EXPECT_EQ((fjp::ParseToType<int, fjp::IntParser>("-1192.0")), -1192);

    EXPECT_THROW_TEXT(
        (fjp::ParseToType<int, fjp::IntParser>("3.01")),
        fjp::ParseError,
        "Parse error at pos 4, path '': integer was expected, but "
        "double found, the latest token was 3.01"
    );
}

TEST(JsonStringParser, Double) {
    EXPECT_DOUBLE_EQ((fjp::ParseToType<double, fjp::DoubleParser>("1.23")), 1.23);
    EXPECT_DOUBLE_EQ((fjp::ParseToType<double, fjp::DoubleParser>("-20")), -20.0);
    EXPECT_DOUBLE_EQ((fjp::ParseToType<double, fjp::DoubleParser>("0")), 0);
    EXPECT_DOUBLE_EQ((fjp::ParseToType<double, fjp::DoubleParser>("123.456")), 123.456);

    EXPECT_THROW_TEXT(
        (fjp::ParseToType<double, fjp::DoubleParser>("123.456a")),
        fjp::ParseError,
        "Parse error at pos 7, path '': The document root must not "
        "be followed by other values."
    );
    EXPECT_THROW_TEXT(
        (fjp::ParseToType<double, fjp::DoubleParser>("[]")),
        fjp::ParseError,
        "Parse error at pos 0, path '': number was expected, but array found"
    );
    EXPECT_THROW_TEXT(
        (fjp::ParseToType<double, fjp::DoubleParser>("{}")),
        fjp::ParseError,
        "Parse error at pos 0, path '': number was expected, but object found"
    );
}

TEST(JsonStringParser, DoublePrecision) {
    static_assert(56.411117000000004 != 56.411117);
    constexpr auto kPreciseDoubleString = "56.411117000000004";
    EXPECT_EQ(fmt::to_string(fjp::ParseToType<double, fjp::DoubleParser>(kPreciseDoubleString)), kPreciseDoubleString);
}

TEST(JsonStringParser, Int64Overflow) {
    std::string input{std::to_string(-1ULL)};

    EXPECT_THROW_TEXT(
        (fjp::ParseToType<int64_t, fjp::Int64Parser>(input)),
        fjp::ParseError,
        fmt::format(
            "Parse error at pos 20, path '': Failed to convert {} 18446744073709551615 into {} "
            "due to positive integer overflow, the latest token was 18446744073709551615",
            compiler::GetTypeName<std::uint64_t>(),
            compiler::GetTypeName<std::int64_t>()
        )
    );
}

class EmptyObjectParser final : public fjp::BaseParser {
protected:
    void StartObject() override {}

    void EndObject() override { parser_state_->PopMe(*this); }

    std::string Expected() const override { return "'}'"; }
    std::string GetPathItem() const override { return {}; }
};

TEST(JsonStringParser, EmptyObject) {
    const std::string input{"{}"};

    EmptyObjectParser obj_parser;

    fjp::ParserState state;
    state.PushParser(obj_parser);
    EXPECT_NO_THROW(state.ProcessInput(input));
}

TEST(JsonStringParser, EmptyObjectKey) {
    std::string input{"{\"key\":1}"};

    EmptyObjectParser obj_parser;

    fjp::ParserState state;
    state.PushParser(obj_parser);
    EXPECT_THROW_TEXT(
        state.ProcessInput(input),
        fjp::ParseError,
        "Parse error at pos 6, path '': '}' was "
        "expected, but field 'key' found, the latest token was \"key\""
    );
}

class PopsOnObjectStartParser final : public fjp::BaseParser {
protected:
    void StartObject() override { parser_state_->PopMe(*this); }

    std::string Expected() const override { return "object"; }
    std::string GetPathItem() const override { return {}; }
};

TEST(JsonStringParser, ParserFinishesBeforeJsonDocument) {
    PopsOnObjectStartParser parser;
    fjp::ParserState parser_state;
    parser_state.PushParser(parser);

    EXPECT_THROW_TEXT(
        parser_state.ProcessInput("{}"),
        fjp::ParseError,
        "Parse error at pos 1, path '': Symbols after end of document, the latest token was {"
    );
}

TEST(JsonStringParser, EmptyParserStack) {
    fjp::ParserState parser_state;

    EXPECT_THROW_TEXT(
        parser_state.ProcessInput("null"),
        fjp::ParseError,
        "Parse error at pos 0, path '': Symbols after end of document"
    );
}

struct IntObject final {
    int64_t field{0};

    bool operator==(const IntObject&) const = default;
};

class IntObjectParser final : public fjp::TypedParser<IntObject> {
public:
    void Reset() override { has_field_ = false; }

protected:
    void StartObject() override {}

    void Key(std::string_view key) override {
        if (key == "field") {
            key_ = key;
            has_field_ = true;
            field_parser_.Reset();
            field_parser_.Subscribe(field_sink_);
            parser_state_->PushParser(field_parser_);
        } else {
            throw fjp::InternalParseError("Bad field for IntObject ('" + std::string(key) + ")");
        }
    }

    void EndObject() override {
        if (!has_field_) {
            throw fjp::InternalParseError("Missing required field 'field'");
        }
        SetResult(std::move(result_));
    }

    // Note: not strictly correct
    std::string Expected() const override { return "'{'"; }

    std::string GetPathItem() const override { return key_; }

private:
    IntObject result_;
    fjp::Int64Parser field_parser_;
    std::string key_;
    fjp::SubscriberSink<int64_t> field_sink_{result_.field};
    bool has_field_{false};
};

TEST(JsonStringParser, IntObject) {
    const std::string input("{\"field\": 234}");
    EXPECT_EQ((fjp::ParseToType<IntObject, IntObjectParser>(input)), IntObject({234}));
}

TEST(JsonStringParser, IntObjectWrongFieldType) {
    EXPECT_THROW_TEXT(
        (fjp::ParseToType<IntObject, IntObjectParser>(R"({"field": "wrong"})")),
        fjp::ParseError,
        "Parse error at pos 17, path 'field': integer was expected, but string found, "
        "the latest token was : \"wrong\""
    );
}

TEST(JsonStringParser, IntObjectNoField) {
    std::string input("{}");

    EXPECT_THROW_TEXT(
        (fjp::ParseToType<IntObject, IntObjectParser>(input)),
        fjp::ParseError,
        "Parse error at pos 1, path '': Missing required field 'field'"
    );
}

TEST(JsonStringParser, ArrayIntObjectNoField) {
    std::string input("[{}]");

    IntObjectParser obj_parser;
    fjp::ArrayParser<IntObject, IntObjectParser> array_parser(obj_parser);

    std::vector<IntObject> result;
    fjp::SubscriberSink<decltype(result)> sink(result);
    array_parser.Reset();
    array_parser.Subscribe(sink);
    fjp::ParserState state;
    state.PushParser(array_parser);

    EXPECT_THROW_TEXT(
        state.ProcessInput(input),
        fjp::ParseError,
        "Parse error at pos 2, path '[0]': Missing required field 'field'"
    );
}

TEST(JsonStringParser, ArrayIntErrorMsg) {
    fjp::IntParser obj_parser;
    fjp::ArrayParser<int, fjp::IntParser> array_parser(obj_parser);

    std::vector<int> result;
    fjp::SubscriberSink<decltype(result)> sink(result);
    array_parser.Reset();
    array_parser.Subscribe(sink);
    fjp::ParserState state;
    state.PushParser(array_parser);

    EXPECT_THROW_TEXT(
        state.ProcessInput("1"),
        fjp::ParseError,
        "Parse error at pos 1, path '': array was expected, but "
        "integer found, the latest token was 1"
    );
}

TEST(JsonStringParser, ArrayInt) {
    const std::string input("[1,2,3]");
    std::vector<int64_t> result{};

    fjp::Int64Parser int_parser;
    fjp::ArrayParser<int64_t, fjp::Int64Parser> parser(int_parser);
    fjp::SubscriberSink<decltype(result)> sink(result);
    parser.Reset();
    parser.Subscribe(sink);

    fjp::ParserState state;
    state.PushParser(parser);
    state.ProcessInput(input);
    EXPECT_EQ(result, (std::vector<int64_t>{1, 2, 3}));
}

TEST(JsonStringParser, ArrayNullableItems) {
    using Item = std::optional<std::string>;
    using ItemParser = fjp::NullableItemParser<Item, fjp::StringParser>;

    fjp::StringParser string_parser;
    ItemParser item_parser(string_parser);
    fjp::ArrayParser<Item, ItemParser> parser(item_parser);

    EXPECT_EQ(
        fjp::impl::ParseSingle(parser, R"(["id", null, null, "next"])"),
        (std::vector<Item>{"id", std::nullopt, std::nullopt, "next"})
    );
}

TEST(JsonStringParser, ArrayArrayInt) {
    const std::string input("[[1],[],[2,3,4]]");
    std::vector<std::vector<int64_t>> result{};

    fjp::Int64Parser int_parser;
    using Subparser = fjp::ArrayParser<int64_t, fjp::Int64Parser>;
    Subparser subparser(int_parser);
    fjp::ArrayParser<std::vector<int64_t>, Subparser> parser(subparser);
    fjp::SubscriberSink<decltype(result)> sink(result);
    parser.Reset();
    parser.Subscribe(sink);

    fjp::ParserState state;
    state.PushParser(parser);
    state.ProcessInput(input);
    EXPECT_EQ(result, (std::vector<std::vector<int64_t>>{{1}, {}, {2, 3, 4}}));
}

TEST(JsonStringParser, ArrayBool) {
    const std::string input{"[true, false, true]"};
    std::vector<bool> result;

#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ <= 9
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Warray-bounds"  // https://gcc.gnu.org/bugzilla/show_bug.cgi?id=59124
#endif

    fjp::BoolParser bool_parser;
    fjp::ArrayParser<bool, fjp::BoolParser> parser(bool_parser);
    fjp::SubscriberSink<decltype(result)> sink(result);
    parser.Reset();
    parser.Subscribe(sink);

    fjp::ParserState state;
    state.PushParser(parser);
    state.ProcessInput(input);
    EXPECT_EQ(result, (std::vector<bool>{true, false, true}));

#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ <= 9
#pragma GCC diagnostic pop
#endif
}

template <class T>
struct JsonStringParserMap : public ::testing::Test {
    using Map = T;
};

using Maps = ::testing::Types<std::map<std::string, int>, std::unordered_map<std::string, int>>;
TYPED_TEST_SUITE(JsonStringParserMap, Maps);

TYPED_TEST(JsonStringParserMap, Map) {
    using Map = typename TestFixture::Map;

    fjp::IntParser int_parser;
    fjp::MapParser<Map, fjp::IntParser> parser{int_parser};

    Map result;
    fjp::SubscriberSink<decltype(result)> sink(result);
    parser.Reset();
    parser.Subscribe(sink);
    fjp::ParserState state;
    state.PushParser(parser);
    state.ProcessInput(R"({"key": 1, "other": 3})");
    EXPECT_EQ(result, (Map{{"key", 1}, {"other", 3}}));
}

TYPED_TEST(JsonStringParserMap, Empty) {
    using Map = typename TestFixture::Map;

    fjp::IntParser int_parser;
    fjp::MapParser<Map, fjp::IntParser> parser{int_parser};

    Map result;
    fjp::SubscriberSink<decltype(result)> sink(result);
    parser.Reset();
    parser.Subscribe(sink);
    fjp::ParserState state;
    state.PushParser(parser);
    state.ProcessInput(R"({})");
    EXPECT_EQ(result, (Map{}));
}

TYPED_TEST(JsonStringParserMap, Invalid) {
    using Map = typename TestFixture::Map;

    fjp::IntParser int_parser;
    fjp::MapParser<Map, fjp::IntParser> parser{int_parser};

    Map result;
    fjp::SubscriberSink<decltype(result)> sink(result);
    parser.Reset();
    parser.Subscribe(sink);
    fjp::ParserState state;
    state.PushParser(parser);

    EXPECT_THROW_TEXT(
        state.ProcessInput(R"(123)"),
        fjp::ParseError,
        "Parse error at pos 3, path '': object was expected, but "
        "integer found, the latest token was 123"
    );

    EXPECT_THROW_TEXT(
        state.ProcessInput(R"({{"key": 1}})"),
        fjp::ParseError,
        "Parse error at pos 1, path '': Missing a name for object member."
    );

    EXPECT_THROW_TEXT(
        state.ProcessInput(R"(}{)"),
        fjp::ParseError,
        "Parse error at pos 0, path '': The document is empty."
    );
}

TEST(JsonStringParser, JsonValue) {
    const std::string inputs[] = {
        R"([1, "123", "", -2, 3.5, {"key": 1, "other": {"key2": 2}}, {}])",
        R"({})",
    };
    for (const auto& input : inputs) {
        auto value_str = formats::json::FromString(input);
        auto value_sax = fjp::ParseToType<formats::json::Value, fjp::JsonValueParser>(input);
        EXPECT_EQ(value_str, value_sax)
            << "input: " + input + ", str='" + ToString(value_str) + "', sax='" + ToString(value_sax) + "'";
    }
}

TEST(JsonStringParser, JsonValueInvalid) {
    fjp::JsonValueParser parser;

    for (const std::string_view input : {"{", "[", R"({"key":})", R"({"key":[1,})"}) {
        EXPECT_THROW((fjp::impl::ParseSingle(parser, input)), fjp::ParseError);
        EXPECT_EQ(fjp::impl::ParseSingle(parser, R"({"key":1})"), formats::json::FromString(R"({"key":1})"));
    }
}

TEST(JsonStringParser, SimdjsonNestedEvents) {
    constexpr auto kInput = R"({"a\u0062":[null,true,false,-0,-9223372036854775808,18446744073709551615,56.411117000000004,"x\u0000y"],"empty":{}})";
    using fjp::JsonValueParser;
    using formats::json::Value;

    const auto legacy_result = fjp::ParseToType<Value, JsonValueParser>(kInput);
    const formats::json::impl::SimdjsonParsingScope simdjson_scope{ParsingBackend::kSimdjson};

    EXPECT_EQ((fjp::ParseToType<Value, JsonValueParser>(kInput)), legacy_result);
}

TEST(JsonStringParser, SimdjsonCallbackParsesEmbeddedJson) {
    class FirstElementParser final : public fjp::TypedParser<int> {
        void String(std::string_view input) override { SetResult(formats::json::FromString(input)[0].As<int>()); }

        std::string Expected() const override { return "string"; }

        std::string GetPathItem() const override { return {}; }
    };

    const formats::json::impl::SimdjsonParsingScope simdjson_scope{ParsingBackend::kSimdjson};
    FirstElementParser item;
    fjp::ArrayParser<int, FirstElementParser> parser{item};

    EXPECT_EQ(fjp::impl::ParseSingle(parser, R"(["[1,2,3]","[4,5,6]"])"), (std::vector{1, 4}));
}

TEST(JsonStringParser, DefaultBackendFollowsServiceExperiment) {
    constexpr auto kInput = "\"\xff\"";
    using fjp::JsonValueParser;
    using formats::json::Value;

    EXPECT_EQ((fjp::ParseToType<Value, JsonValueParser>(kInput)).As<std::string>(), "\xff");

    const formats::json::impl::SimdjsonParsingScope simdjson_scope{ParsingBackend::kSimdjson};
    EXPECT_THROW((fjp::ParseToType<Value, JsonValueParser>(kInput)), fjp::ParseError);
}

TEST(JsonStringParser, BackendIsFixedAtConstruction) {
    constexpr std::string_view kInvalidUtf8 = "\"\xff\"";

    fjp::StringParser legacy_parser;
    fjp::ParserState legacy_state;
    const formats::json::impl::SimdjsonParsingScope simdjson_scope{ParsingBackend::kSimdjson};
    fjp::StringParser simdjson_parser;
    fjp::ParserState simdjson_state;

    legacy_state.PushParser(legacy_parser);
    EXPECT_NO_THROW(legacy_state.ProcessInput(kInvalidUtf8));

    const formats::json::impl::SimdjsonParsingScope legacy_scope{ParsingBackend::kRapidJson};
    simdjson_state.PushParser(simdjson_parser);
    EXPECT_THROW(simdjson_state.ProcessInput(kInvalidUtf8), fjp::ParseError);
}

TEST(JsonStringParser, SimdjsonRejectsMalformedDocuments) {
    const formats::json::impl::SimdjsonParsingScope simdjson_scope{ParsingBackend::kSimdjson};
    fjp::JsonValueParser parser;
    constexpr std::string_view kInputs[] = {
        R"({"a":[1,]})",
        R"({"a":nullx})",
        "[nullx]",
        "[falsX]",
        "falsX",
        R"({} {})",
        std::string_view{"{}\0x", 4},
        "\"\xff\"",
    };

    for (const auto input : kInputs) {
        SCOPED_TRACE(input);
        EXPECT_THROW(fjp::impl::ParseSingle(parser, input), fjp::ParseError);
    }
}

TEST(JsonStringParser, SimdjsonRootNumberWithTrailingWhitespace) {
    const formats::json::impl::SimdjsonParsingScope scope{ParsingBackend::kSimdjson};
    std::string input{"1.5"};
    for (int i = 0; i < 275; ++i) {
        input += " \t\r\n";
    }

    EXPECT_EQ((fjp::ParseToType<double, fjp::DoubleParser>(input)), 1.5);
    EXPECT_THROW((fjp::ParseToType<double, fjp::DoubleParser>(input + '\v')), fjp::ParseError);
    EXPECT_THROW((fjp::ParseToType<double, fjp::DoubleParser>(input + '2')), fjp::ParseError);
}

TEST(JsonStringParser, SimdjsonLongRootDecimal) {
    const formats::json::impl::SimdjsonParsingScope scope{ParsingBackend::kSimdjson};
    const auto decimal = "0.5" + std::string(1100, '0');

    EXPECT_EQ((fjp::ParseToType<double, fjp::DoubleParser>(decimal)), 0.5);
    EXPECT_EQ((fjp::ParseToType<double, fjp::DoubleParser>(" \t" + decimal + "\n")), 0.5);
    EXPECT_EQ((fjp::ParseToType<double, fjp::DoubleParser>(decimal + "e1")), 5.0);
    EXPECT_THROW((fjp::ParseToType<double, fjp::DoubleParser>(decimal + "e")), fjp::ParseError);
    EXPECT_THROW((fjp::ParseToType<double, fjp::DoubleParser>(decimal + " 1")), fjp::ParseError);
}

TEST(JsonStringParser, SimdjsonUnclosedStringReportsUnknownPosition) {
    const formats::json::impl::SimdjsonParsingScope scope{ParsingBackend::kSimdjson};
    fjp::JsonValueParser parser;
    UEXPECT_THROW_MSG(fjp::impl::ParseSingle(parser, R"([1,"unfinished)"), fjp::ParseError, "at unknown position");
}

TEST(JsonStringParser, SimdjsonEnforcesDepthLimit) {
    const auto input =
        std::string(formats::json::kDepthParseLimit + 1, '[') + "null" +
        std::string(formats::json::kDepthParseLimit + 1, ']');

    const formats::json::impl::SimdjsonParsingScope simdjson_scope{ParsingBackend::kSimdjson};
    fjp::JsonValueParser parser;
    UEXPECT_THROW_MSG(
        fjp::impl::ParseSingle(parser, input),
        fjp::ParseError,
        fmt::format("Exceeded maximum allowed JSON depth of: {}", formats::json::kDepthParseLimit)
    );
}

TEST(JsonStringParser, RawString) {
    const std::string inputs[] = {
        R"(null)",
        R"(true)",
        R"(-42)",
        R"(56.411117000000004)",
        R"("string\nvalue")",
        R"([1, "two", false])",
        R"({"key": 1, "nested": {"array": [null]}})",
    };

    for (const auto& input : inputs) {
        const auto raw_string = fjp::ParseToType<formats::json::RawString, fjp::JsonRawStringParser>(input);
        EXPECT_EQ(raw_string.GetView(), formats::json::ToString(formats::json::FromString(input)))
            << "input: " << input;
    }
}

TEST(JsonStringParser, RawStringArray) {
    fjp::JsonRawStringParser item_parser;
    fjp::ArrayParser<formats::json::RawString, fjp::JsonRawStringParser> parser{item_parser};

    const auto result = fjp::impl::ParseSingle(parser, R"([{"key": 1}, [2, 3], "four"])");

    ASSERT_EQ(result.size(), 3);
    EXPECT_EQ(result[0].GetView(), R"({"key":1})");
    EXPECT_EQ(result[1].GetView(), R"([2,3])");
    EXPECT_EQ(result[2].GetView(), R"("four")");
}

TEST(JsonStringParser, RawStringInvalid) {
    fjp::JsonRawStringParser parser;

    EXPECT_THROW((fjp::impl::ParseSingle(parser, R"({"key":})")), fjp::ParseError);
    EXPECT_EQ(fjp::impl::ParseSingle(parser, R"({"key": 1})").GetView(), R"({"key":1})");
}

namespace {
std::string GenerateNestedJson(std::size_t depth) {
    std::string result{};
    result.reserve(depth * 8);

    for (std::size_t i = 0; i < depth; ++i) {
        result.append("{\"o\":");
    }
    result.append("{}");
    for (std::size_t i = 0; i < depth; ++i) {
        result.push_back('}');
        if (i + 2 == depth) {
            result.append(",\"nonsense\"");
        }
    }

    return result;
}

class SingleFrameNestedArrayParser final : public fjp::BaseParser {
protected:
    void Null() override {}

    void StartArray() override { ++open_array_count_; }

    void EndArray() override {
        UASSERT(open_array_count_ > 0);
        --open_array_count_;
        if (open_array_count_ == 0) {
            parser_state_->PopMe(*this);
        }
    }

    std::string Expected() const override { return "array"; }
    std::string GetPathItem() const override { return {}; }

private:
    std::size_t open_array_count_{0};
};
}  // namespace

TEST(JsonStringParser, JsonValueDepth) {
    const auto input = GenerateNestedJson(formats::json::kDepthParseLimit + 1);

    for (std::size_t i = 1; i <= 100; ++i) {
        UEXPECT_THROW_MSG(
            (fjp::ParseToType<formats::json::Value, fjp::JsonValueParser>(input)),
            formats::json::parser::BaseError,
            "Exceeded maximum allowed JSON depth of: 128"
        );
    }

    UEXPECT_THROW_MSG(
        (fjp::ParseToType<formats::json::RawString, fjp::JsonRawStringParser>(input)),
        formats::json::parser::BaseError,
        "Exceeded maximum allowed JSON depth of: 128"
    );
}

TEST(JsonStringParser, JsonDepthLimitDoesNotDependOnParserStack) {
    const std::string input =
        std::string(formats::json::kDepthParseLimit + 1, '[') + "null" +
        std::string(formats::json::kDepthParseLimit + 1, ']');
    SingleFrameNestedArrayParser parser;
    fjp::ParserState parser_state;
    parser_state.PushParser(parser);

    UEXPECT_THROW_MSG(
        parser_state.ProcessInput(input),
        formats::json::parser::BaseError,
        fmt::format("Exceeded maximum allowed JSON depth of: {}", formats::json::kDepthParseLimit)
    );
}

TEST(JsonStringParser, JsonValueLeak) {
    const auto input = GenerateNestedJson(formats::json::kDepthParseLimit - 2);

    for (std::size_t i = 1; i <= 100; ++i) {
        UEXPECT_THROW_MSG(
            (fjp::ParseToType<formats::json::Value, fjp::JsonValueParser>(input)),
            formats::json::parser::ParseError,
            "Missing a colon after a name of object member."
        );
    }
}

TEST(JsonStringParser, JsonValueBad) {
    const std::string inputs[] = {
        R"({)",         //
        R"()",          //
        R"({}})",       //
        R"(})",         //
        R"({"key")",    //
        R"({"key)",     //
        R"({"key":1)",  //
        R"([)",         //
        R"(1 2)",       //
    };
    for (const auto& input : inputs) {
        EXPECT_THROW((fjp::ParseToType<formats::json::Value, fjp::JsonValueParser>(input)), fjp::ParseError);
    }
}

TEST(JsonStringParser, NestedInvalidDelimiterError) {
    EXPECT_THROW_TEXT(
        (fjp::ParseToType<formats::json::Value, fjp::JsonValueParser>("[}]")),
        fjp::ParseError,
        "Parse error at pos 1, path '': Invalid value."
    );
}

TEST(JsonStringParser, InvalidDocumentStartDelimiterError) {
    constexpr std::string_view kInputs[] = {"]", "}", ",", ":"};

    for (const auto input : kInputs) {
        EXPECT_THROW_TEXT(
            (fjp::ParseToType<formats::json::Value, fjp::JsonValueParser>(input)),
            fjp::ParseError,
            "Parse error at pos 0, path '': The document is empty."
        );
    }
}

TEST(JsonStringParser, BomSymbol) {
    const std::string input =
        "{\r\n\"track_id\": \"0000436301831\",\r\n\"service\": "
        "\"boxberry\",\r\n\"status\": \"pickedup\"\r\n}";
    auto value_str = formats::json::FromString(input);
    auto value_sax = fjp::ParseToType<formats::json::Value, fjp::JsonValueParser>(input);
    EXPECT_EQ(value_str, value_sax);
}

TEST(JsonStringParser, ZeroByte) {
    EXPECT_THROW_TEXT(
        (fjp::ParseToType<formats::json::Value, fjp::JsonValueParser>(std::string_view{"{}\0z", 4})),
        formats::json::parser::BaseError,
        "Parse error at pos 2, path '': The document root must not be followed by other values."
    );
}

USERVER_NAMESPACE_END
