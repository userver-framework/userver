#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>

#include <userver/utest/assert_macros.hpp>

#include <userver/chaotic/sax_parser.hpp>
#include <userver/chaotic/validators/min_items.hpp>
#include <userver/chaotic/validators/minimum.hpp>
#include <userver/chaotic/validators/pattern.hpp>
#include <userver/formats/json/inline.hpp>
#include <userver/formats/json/parser/int_parser.hpp>
#include <userver/formats/json/parser/typed_parser.hpp>
#include <userver/utils/string_literal.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

namespace sax = chaotic::sax;

TEST(SaxParser, Bool)
{
    using Parser = sax::Parser<chaotic::Primitive<bool>>;
    auto input = "true";
    auto result = formats::json::parser::ParseToType<bool, Parser>(input);
    EXPECT_TRUE(result);
}

TEST(SaxParser, Int32)
{
    using Parser = sax::Parser<chaotic::Primitive<std::int32_t>>;
    auto input = "123";
    auto result = formats::json::parser::ParseToType<std::int32_t, Parser>(input);
    EXPECT_EQ(result, 123);
}

TEST(SaxParser, Int64)
{
    using Parser = sax::Parser<chaotic::Primitive<std::int64_t>>;
    auto input = "1234";
    auto result = formats::json::parser::ParseToType<std::int64_t, Parser>(input);
    EXPECT_EQ(result, 1234);
}

TEST(SaxParser, ParseToTypeWithOverloadedSubscribe) {
    namespace fjp = formats::json::parser;
    class ProxyParser final {
    public:
        using ResultType = fjp::IntParser::ResultType;

        void Reset() { parser_.Reset(); }

        void Subscribe(fjp::Subscriber<ResultType>& subscriber) { parser_.Subscribe(subscriber); }

        void Subscribe(fjp::Subscriber<std::optional<ResultType>>&) { FAIL() << "Selected the nullable overload"; }

        auto& GetParser() { return parser_; }

    private:
        fjp::IntParser parser_;
    };

    EXPECT_EQ((fjp::ParseToType<ProxyParser::ResultType, ProxyParser>("42")), 42);
}

TEST(SaxParser, Double)
{
    using Parser = sax::Parser<chaotic::Primitive<double>>;
    auto input = "12.34";
    auto result = formats::json::parser::ParseToType<double, Parser>(input);
    EXPECT_DOUBLE_EQ(result, 12.34);
}

TEST(SaxParser, Float)
{
    using Parser = sax::Parser<chaotic::Primitive<float>>;
    auto input = "12.34";
    auto result = formats::json::parser::ParseToType<float, Parser>(input);
    EXPECT_FLOAT_EQ(result, 12.34);
}

TEST(SaxParser, String)
{
    using Parser = sax::Parser<chaotic::Primitive<std::string>>;
    auto input = "\"foo bar baz\"";
    auto result = formats::json::parser::ParseToType<std::string, Parser>(input);
    EXPECT_EQ(result, "foo bar baz");
}

TEST(SaxParser, StringPattern) {
    static constexpr utils::StringLiteral kPatternFooStar = "foo.*";

    using Parser = sax::Parser<chaotic::Primitive<std::string, chaotic::Pattern<kPatternFooStar>>>;
    auto input = "\"not matching\"";

    UEXPECT_THROW_MSG(
        (formats::json::parser::ParseToType<std::string, Parser>(input)),
        formats::json::parser::ParseError,
        "doesn't match regex"
    );
}

TEST(SaxParser, PrimitiveValidator)
{
    static constexpr auto kMinimum = 10;
    using Parser = sax::Parser<chaotic::Primitive<std::int32_t, chaotic::Minimum<kMinimum>>>;

    auto input = "123";
    auto result = formats::json::parser::ParseToType<std::int32_t, Parser>(input);
    EXPECT_EQ(result, 123);

    input = "1";
    UEXPECT_THROW((formats::json::parser::ParseToType<std::int32_t, Parser>(input)), formats::json::parser::ParseError);
}

enum class EnumInt {
    kOne,
    kTwo,
};

EnumInt Convert(std::int64_t i, chaotic::convert::To<EnumInt>) {
    switch (i) {
        case 1:
            return EnumInt::kOne;
        case 2:
            return EnumInt::kTwo;
        default:
            UINVARIANT(false, "");
    }
}

TEST(SaxParser, EnumInt)
{
    using Parser = sax::Parser<EnumInt>;

    auto input = "1";
    auto result = formats::json::parser::ParseToType<EnumInt, Parser>(input);
    EXPECT_EQ(result, EnumInt::kOne);
}

enum class EnumString {
    kOne,
    kTwo,
};

EnumString Convert(std::string_view str, chaotic::convert::To<EnumString>) {
    if (str == "one") {
        return EnumString::kOne;
    } else if (str == "two") {
        return EnumString::kTwo;
    } else {
        UINVARIANT(false, "");
    }
}

TEST(SaxParser, EnumString)
{
    using Parser = sax::Parser<EnumString>;

    auto input = "\"one\"";
    auto result = formats::json::parser::ParseToType<EnumString, Parser>(input);
    EXPECT_EQ(result, EnumString::kOne);
}

TEST(SaxParser, Array)
{
    using Parser = sax::Parser<chaotic::Array<std::int32_t, std::vector<std::int32_t>>>;

    auto input = "[1, 2, 3]";
    auto result = formats::json::parser::ParseToType<std::vector<std::int32_t>, Parser>(input);
    EXPECT_EQ(result, (std::vector{1, 2, 3}));
}

TEST(SaxParser, ArrayRaw)
{
    using Parser = sax::Parser<std::vector<std::int32_t>>;

    auto input = "[1, 2, 3]";
    auto result = formats::json::parser::ParseToType<std::vector<std::int32_t>, Parser>(input);
    EXPECT_EQ(result, (std::vector{1, 2, 3}));
}

TEST(SaxParser, ArrayWithValidator)
{
    using Parser = sax::Parser<chaotic::Array<std::int32_t, std::vector<std::int32_t>, chaotic::MinItems<1>>>;

    auto input = "[1, 2, 3]";
    auto result = formats::json::parser::ParseToType<std::vector<std::int32_t>, Parser>(input);
    EXPECT_EQ(result, (std::vector{1, 2, 3}));

    input = "[]";
    UEXPECT_THROW(
        (formats::json::parser::ParseToType<std::vector<std::int32_t>, Parser>(input)),
        formats::json::parser::ParseError
    );
}

TEST(SaxParser, ArrayOfArrayOfInt)
{
    using ArrayOfArray =
        chaotic::Array<chaotic::Array<std::int32_t, std::vector<std::int32_t>>, std::vector<std::vector<std::int32_t>>>;
    using Parser = sax::Parser<ArrayOfArray>;

    auto input = "[[1, 2, 3]]";
    auto result = formats::json::parser::ParseToType<std::vector<std::vector<int>>, Parser>(input);
    EXPECT_EQ(result, (std::vector<std::vector<int>>{std::vector{1, 2, 3}}));
}

struct X {
    int field{99};
    std::optional<bool> ok;
    std::string data;

    formats::json::Value extra{};

    auto tie() const { return std::tie(field, ok, data, extra); }

    bool operator==(const X& other) const { return tie() == other.tie(); }
};

constexpr utils::StringLiteral kField = "field";
constexpr utils::StringLiteral kData = "data";
constexpr utils::StringLiteral kOk = "ok";

constexpr utils::StringLiteral kDataDefault = "foo";

TEST(SaxParser, DirectlyInitializesHandWrittenObjectAfterValidatingFields) {
    static int default_initializations = 0;
    default_initializations = 0;
    struct HandWritten {
        int field{++default_initializations};
        std::optional<bool> ok;
        int unlisted{7};
    };
    using Parser = sax::Parser<chaotic::Object<
        HandWritten,
        chaotic::UnknownFields::Ignore,
        chaotic::Field<HandWritten, chaotic::Required<int>, &HandWritten::field, kField>,
        chaotic::Field<HandWritten, chaotic::Optional<bool>, &HandWritten::ok, kOk>>>;

    UEXPECT_THROW_MSG(
        (formats::json::parser::ParseToType<HandWritten, Parser>("{}")),
        formats::json::parser::ParseError,
        "missing required field 'field'"
    );
    EXPECT_EQ(default_initializations, 0);

    const auto result = formats::json::parser::ParseToType<HandWritten, Parser>(R"({"ok":true,"field":12})");
    EXPECT_EQ(result.field, 12);
    EXPECT_EQ(result.unlisted, 7);
    EXPECT_EQ(result.ok, true);
    EXPECT_EQ(default_initializations, 0);
}

TEST(SaxParser, ObjectUnknownIgnore)
{
    using DataMode = chaotic::Defaulted<std::string, utils::StringLiteral, kDataDefault>;
    static_assert(chaotic::IsDefaulted<DataMode>::value);
    using Parser = sax::Parser<chaotic::Object<
        X,
        chaotic::UnknownFields::Ignore,
        chaotic::Field<X, chaotic::Required<int>, &X::field, kField>,
        chaotic::Field<X, chaotic::Optional<bool>, &X::ok, kOk>,
        chaotic::Field<X, DataMode, &X::data, kData>>>;

    auto input = "{\"field\": 12}";
    auto result = formats::json::parser::ParseToType<X, Parser>(input);
    EXPECT_EQ(result, (X{12, {}, "foo", {}}));

    input = R"({"field": 12, "unknown": 55})";
    result = formats::json::parser::ParseToType<X, Parser>(input);
    EXPECT_EQ(result, (X{12, {}, "foo", {}}));

    input = R"({"field": 13, "ok": true})";
    result = formats::json::parser::ParseToType<X, Parser>(input);
    EXPECT_EQ(result, (X{13, true, "foo", {}}));

    input = "{}";
    UEXPECT_THROW((formats::json::parser::ParseToType<X, Parser>(input)), formats::json::parser::ParseError);
}

using DefaultedDataObject = chaotic::Object<
    X,
    chaotic::UnknownFields::Ignore,
    chaotic::Field<X, chaotic::Required<int>, &X::field, kField>,
    chaotic::Field<X, chaotic::Optional<bool>, &X::ok, kOk>,
    chaotic::Field<X, chaotic::Defaulted<std::string, utils::StringLiteral, kDataDefault>, &X::data, kData>>;

TEST(SaxParser, ObjectDefaultedPresent)
{
    using Parser = sax::Parser<DefaultedDataObject>;

    auto input = R"({"field": 12, "data": "bar"})";
    auto result = formats::json::parser::ParseToType<X, Parser>(input);
    EXPECT_EQ(result, (X{12, {}, "bar", {}}));

    input = R"({"data": "", "field": 13})";
    result = formats::json::parser::ParseToType<X, Parser>(input);
    EXPECT_EQ(result, (X{13, {}, "", {}}));
}

TEST(SaxParser, ArrayOfObjectsDefaultedPresentAndAbsent)
{
    using Parser = sax::Parser<chaotic::Array<DefaultedDataObject, std::vector<X>>>;

    auto input = R"([{"field": 1, "data": "bar"}, {"field": 2}, {"field": 3, "data": "baz"}])";
    auto result = formats::json::parser::ParseToType<std::vector<X>, Parser>(input);
    const std::vector<X> expected{
        X{1, {}, "bar", {}},
        X{2, {}, "foo", {}},
        X{3, {}, "baz", {}},
    };
    EXPECT_EQ(result, expected);
}

namespace {

std::string GetDefaultData() { return "default"; }

const utils::StringLiteral& GetDefaultDataView() { return kDataDefault; }

}  // namespace

TEST(SaxParser, DefaultGetterReturningValue)
{
    using Mode = chaotic::DefaultedLazy<std::string, GetDefaultData>;
    static_assert(std::is_same_v<decltype(Mode::GetDefaultValue()), std::string>);
    struct DataObject {
        std::string data;
    };
    using Field = chaotic::Field<DataObject, Mode, &DataObject::data, kData>;
    using Parser = sax::Parser<chaotic::Object<DataObject, chaotic::UnknownFields::Ignore, Field>>;
    EXPECT_EQ((formats::json::parser::ParseToType<DataObject, Parser>("{}")).data, "default");
}

TEST(SaxParser, DefaultGetterReturningReference) {
    using Mode = chaotic::DefaultedLazy<std::string, GetDefaultDataView>;
    static_assert(chaotic::IsDefaulted<Mode>::value);
    static_assert(std::is_same_v<decltype(Mode::GetDefaultValue()), const utils::StringLiteral&>);
    EXPECT_EQ(&Mode::GetDefaultValue(), &kDataDefault);
}

TEST(SaxParser, ObjectUnknownStore)
{
    using Parser = sax::Parser<chaotic::Object<
        X,
        chaotic::UnknownFields::StoreJson,
        chaotic::Field<X, chaotic::Required<int>, &X::field, kField>,
        chaotic::Field<X, chaotic::Optional<bool>, &X::ok, kOk>,
        chaotic::Field<X, chaotic::Defaulted<std::string, utils::StringLiteral, kDataDefault>, &X::data, kData>>>;

    auto input = R"({"field": 12, "foo": 42, "bar": false})";
    auto result = formats::json::parser::ParseToType<X, Parser>(input);
    EXPECT_EQ(result, (X{12, {}, "foo", formats::json::MakeObject("foo", 42, "bar", false)}));
}

TEST(SaxParser, ObjectUnknownError)
{
    using Parser = sax::Parser<chaotic::Object<
        X,
        chaotic::UnknownFields::Forbid,
        chaotic::Field<X, chaotic::Required<int>, &X::field, kField>,
        chaotic::Field<X, chaotic::Optional<bool>, &X::ok, kOk>,
        chaotic::Field<X, chaotic::Defaulted<std::string, utils::StringLiteral, kDataDefault>, &X::data, kData>>>;

    auto input = R"({"field": 12, "unknown": 42})";
    UEXPECT_THROW((formats::json::parser::ParseToType<X, Parser>(input)), formats::json::parser::ParseError);
}

struct DefaultedObject {
    int field{};
    std::string data;
};

TEST(SaxParser, ObjectDefaultsPreserveSuppliedStringsAcrossArrayElements) {
    using Object = chaotic::Object<
        DefaultedObject,
        chaotic::UnknownFields::Ignore,
        chaotic::Field<DefaultedObject, chaotic::Required<int>, &DefaultedObject::field, kField>,
        chaotic::Field<
            DefaultedObject,
            chaotic::Defaulted<std::string, utils::StringLiteral, kDataDefault>,
            &DefaultedObject::data,
            kData>>;
    using Parser = sax::Parser<chaotic::Array<Object, std::vector<DefaultedObject>>>;

    const auto values = formats::json::parser::ParseToType<
        std::vector<DefaultedObject>,
        Parser>(R"([{"field":1,"data":"supplied"},{"field":2},{"field":3,"data":""},{"field":4}])");

    ASSERT_EQ(values.size(), 4);
    EXPECT_EQ(values[0].data, "supplied");
    EXPECT_EQ(values[1].data, "foo");
    EXPECT_EQ(values[2].data, "");
    EXPECT_EQ(values[3].data, "foo");
}

struct TypedExtras {
    std::map<std::string, int> extra;
};

TEST(SaxParser, ObjectTypedExtrasResetAcrossArrayElements) {
    using Object = chaotic::Object<TypedExtras, chaotic::UnknownFields::StoreTyped<chaotic::Primitive<int>>>;
    using Parser = sax::Parser<chaotic::Array<Object, std::vector<TypedExtras>>>;

    const auto values = formats::json::parser::ParseToType<
        std::vector<TypedExtras>,
        Parser>(R"([{"old":1,"same":2},{"new":3,"same":4},{},{"same":5}])");

    ASSERT_EQ(values.size(), 4);
    EXPECT_EQ(values[0].extra, (std::map<std::string, int>{{"old", 1}, {"same", 2}}));
    EXPECT_EQ(values[1].extra, (std::map<std::string, int>{{"new", 3}, {"same", 4}}));
    EXPECT_TRUE(values[2].extra.empty());
    EXPECT_EQ(values[3].extra, (std::map<std::string, int>{{"same", 5}}));
}

}  // namespace

struct SelfRef {
    // int data{1};
    std::optional<utils::Box<SelfRef>> next;
};

template <typename Value>
SelfRef Parse(const Value& /*value*/, formats::parse::To<SelfRef>)
{
    // TODO
    return {};
}

constexpr utils::StringLiteral kNext = "next";

using SelfRefDescriptor = chaotic::Object<
    SelfRef,
    chaotic::UnknownFields::Forbid,
    chaotic::Field<SelfRef, chaotic::Optional<chaotic::Ref<SelfRef>>, &SelfRef::next, kNext>>;

using SelfRefParser = sax::Parser<SelfRefDescriptor>;

[[maybe_unused]] auto ParserOf(chaotic::sax::Type<SelfRef>) -> SelfRefParser;

TEST(SaxParser, ObjectSelfRef)
{
    using Parser = SelfRefParser;

    auto input = R"({"field": 12, "unknown": 42})";
    UEXPECT_THROW((formats::json::parser::ParseToType<SelfRef, Parser>(input)), formats::json::parser::ParseError);
}

USERVER_NAMESPACE_END
