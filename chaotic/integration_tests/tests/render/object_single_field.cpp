#include <string_view>

#include <userver/formats/json/parser/typed_parser.hpp>

// Model a generic caller that only includes the universal parser API.
namespace {

template <typename T, typename Parser>
T ParseWithUniversalApi(std::string_view input) {
    return USERVER_NAMESPACE::formats::json::parser::ParseToType<T, Parser>(input);
}

}  // namespace

#include <cstdint>
#include <initializer_list>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include <userver/formats/json/inline.hpp>
#include <userver/utest/assert_macros.hpp>

#include <userver/chaotic/exception.hpp>
#include <userver/chaotic/io/my/recursive_array_item.hpp>
#include <userver/chaotic/oneof_with_discriminator.hpp>
#include <userver/formats/json/parser/exception.hpp>
#include <userver/formats/json/serialize.hpp>
#include <userver/formats/json/value_builder.hpp>
#include <userver/formats/parse/to.hpp>
#include <userver/formats/serialize/variant.hpp>
#include <userver/formats/yaml/serialize.hpp>
#include <userver/formats/yaml/value.hpp>
#include <userver/utils/trivial_map.hpp>

#include <schemas/object_default_additional_properties.hpp>
#include <schemas/object_single_field.hpp>
#include <schemas/object_single_field_sax_parsers.hpp>
#include <schemas/recursion.hpp>

#include "helper.hpp"

USERVER_NAMESPACE_BEGIN

TEST(Simple, Integer) {
    auto json = formats::json::MakeObject("int3", 1, "integer", 3);
    auto obj = json.As<ns::SimpleObject>();
    EXPECT_EQ(obj.integer, 3);
    EXPECT_EQ(TestToJsonString(obj), TestDomSerializer(obj));
    EXPECT_EQ(TestWriteToStream(obj), TestDomSerializer(obj));
}

TEST(Simple, IntegerSax) {
    auto json = formats::json::MakeObject("int3", 1, "integer", 3);
    auto obj = CallSaxParser<ns::SimpleObject>(ToString(json));
    EXPECT_EQ(obj.integer, 3);
    EXPECT_EQ(TestWriteToStream(obj), TestDomSerializer(obj));
}

TEST(Simple, SaxDefaultsOnlyMissingFields) {
    for (const std::string input : {R"({"int3":1})", R"({"int3":1,"int":7})"}) {
        const auto dom = formats::json::FromString(input).As<ns::SimpleObject>();
        const auto sax = CallSaxParser<ns::SimpleObject>(input);
        EXPECT_EQ(sax, dom);
    }
}

TEST(Simple, StreamDeclaredFieldOverridesTypedExtra) {
    ns::ObjectWithAdditionalPropertiesInt value;
    value.one = 7;
    value.extra = {{"one", 2}, {"another", 3}};
    EXPECT_EQ(TestWriteToStream(value), TestDomSerializer(value));
    EXPECT_EQ(TestToJsonString(value), TestDomSerializer(value));
}

TEST(Simple, StreamDeclaredFieldOverridesJsonExtra) {
    ns::ObjectWithAdditionalPropertiesTrue value;
    value.one = 7;
    value.extra = formats::json::MakeObject("one", 2, "another", 3);
    EXPECT_EQ(TestWriteToStream(value), TestDomSerializer(value));
    EXPECT_EQ(TestToJsonString(value), TestDomSerializer(value));
}

TEST(Simple, DefaultFieldValue) {
    const ns::SimpleObject obj;
    EXPECT_EQ(obj.int_, 1);
}

TEST(Simple, DefaultArrays) {
    const ns::ObjectWithDefaultArrays defaults;
    EXPECT_EQ(defaults.numbers, (std::vector{1, 2}));
    EXPECT_TRUE(defaults.empty.empty());
    EXPECT_EQ(defaults.text, (std::vector<std::string>{"a\"b", "c\\d", "café"}));
    EXPECT_EQ(defaults.labels, (std::set<std::string>{"a", "b"}));
    EXPECT_EQ(
        defaults.limits,
        (std::vector{std::numeric_limits<std::int64_t>::min(), std::numeric_limits<std::int64_t>::max()})
    );
    EXPECT_EQ(defaults.nested, (std::vector<std::vector<int>>{{3, 4}, {5}}));
    ASSERT_EQ(defaults.records.size(), 2);
    EXPECT_EQ(defaults.records[0].name, "first");
    EXPECT_TRUE(defaults.records[0].enabled);
    EXPECT_EQ(defaults.records[1].name, "second");
    EXPECT_FALSE(defaults.records[1].enabled);

    const auto dom = formats::json::MakeObject().As<ns::ObjectWithDefaultArrays>();
    const auto sax = CallSaxParser<ns::ObjectWithDefaultArrays>("{}");
    EXPECT_EQ(dom, defaults);
    EXPECT_EQ(sax, defaults);
}

TEST(Simple, ExplicitArraysOverrideDefaults) {
    const auto json = formats::json::MakeObject(
        "numbers",
        formats::json::MakeArray(9),
        "GetFieldDefaultnumbers",
        "present",
        "empty",
        formats::json::MakeArray("present"),
        "nested",
        formats::json::MakeArray(formats::json::MakeArray(8)),
        "records",
        formats::json::MakeArray(formats::json::MakeObject("name", "override"))
    );
    const auto dom = json.As<ns::ObjectWithDefaultArrays>();
    const auto sax = CallSaxParser<ns::ObjectWithDefaultArrays>(ToString(json));
    EXPECT_EQ(dom, sax);
    EXPECT_EQ(dom.numbers, (std::vector{9}));
    EXPECT_EQ(dom.GetFieldDefaultnumbers, "present");
    EXPECT_EQ(dom.empty, (std::vector<std::string>{"present"}));
    ASSERT_EQ(dom.records.size(), 1);
    EXPECT_EQ(dom.records[0].name, "override");
}

TEST(Simple, ArrayDefaultsApplyIndependentlyToEachRecord) {
    constexpr auto kInput = R"({"records":[{"name":"first","tags":[]},{"name":"second"}]})";
    const auto dom = formats::json::FromString(kInput).As<ns::ObjectWithDefaultArrays>();
    ASSERT_EQ(dom.records.size(), 2);
    EXPECT_TRUE(dom.records[0].tags.s.empty());
    EXPECT_EQ(dom.records[1].tags.s, std::vector<std::string>{"custom"});
    EXPECT_EQ(CallSaxParser<ns::ObjectWithDefaultArrays>(kInput), dom);
}

TEST(Simple, ArrayDefaultsSurviveSerialization) {
    const ns::ObjectWithDefaultArrays defaults;
    const auto json = TestDomSerializer(defaults);
    EXPECT_EQ(json["empty"], formats::json::MakeArray());
    EXPECT_EQ(json["labels"], formats::json::MakeArray("a", "b"));
    EXPECT_EQ(json["records"][0]["tags"], formats::json::MakeArray("custom"));
    EXPECT_EQ(TestToJsonString(defaults), json);
    EXPECT_EQ(TestWriteToStream(defaults), json);
    EXPECT_EQ(json.As<ns::ObjectWithDefaultArrays>(), defaults);
}

TEST(Simple, NullArrayDoesNotUseDefault) {
    using Object = ns::ObjectWithDefaultArrays;
    const auto json = formats::json::MakeObject("numbers", nullptr);
    EXPECT_THROW(json.As<Object>(), formats::json::TypeMismatchException);
    EXPECT_THROW(CallSaxParser<Object>(ToString(json)), formats::json::parser::ParseError);
}

TEST(Simple, ExplicitArraySkipsDefaultConversion) {
    using Object = ns::ObjectWithNestedArrayDefault;
    constexpr auto kInput = R"({"nested":{"numbers":[3]}})";
    const auto object = formats::json::FromString(kInput).As<Object>();
    EXPECT_EQ(object.nested.numbers, (std::vector{my::RecursiveArrayItem{3}}));
    EXPECT_EQ(CallSaxParser<Object>(kInput), object);
    EXPECT_EQ((ParseWithUniversalApi<Object, chaotic::sax::Parser<Object>>(kInput)), object);
    EXPECT_EQ(FromJsonString(kInput, formats::parse::To<Object>{}), object);

    constexpr auto kMissing = R"({"nested":{}})";
    UEXPECT_THROW_MSG(
        formats::json::FromString(kMissing).As<Object>(),
        chaotic::Error<formats::json::Value>,
        "Error at path 'nested.numbers': negative array item"
    );
    UEXPECT_THROW_MSG(CallSaxParser<Object>(kMissing), formats::json::parser::ParseError, "negative array item");
}

TEST(Simple, DiscriminatorSkipsUnselectedArrayDefault) {
    static constexpr chaotic::OneOfStringSettings
        kSettings{"type", utils::TrivialSet([](auto selector) { return selector().Case("numbers").Case("raw"); })};
    using Descriptor =
        chaotic::OneOfWithDiscriminator<&kSettings, ns::ObjectWithConvertedArrayDefault, formats::json::Value>;
    using Result = chaotic::TypeOfDescriptor<Descriptor>;
    using Parser = chaotic::sax::Parser<Descriptor>;

    const auto json = formats::json::MakeObject("type", "raw");
    EXPECT_EQ(std::get<1>(json.As<Descriptor>()), json);
    const auto sax = ParseWithUniversalApi<Result, Parser>(ToString(json));
    EXPECT_EQ(std::get<1>(sax), json);
}

TEST(Simple, DefaultDictSerializationSkipsSchemaDefault) {
    utils::DefaultDict<std::vector<my::RecursiveArrayItem>> dict;
    dict.SetDefault({my::RecursiveArrayItem{3}});
    dict.Set("other", {my::RecursiveArrayItem{5}});
    const auto value = chaotic::ConvertTo<ns::DefaultDictWithArrayDefault>(dict);
    EXPECT_EQ(TestDomSerializer(value), formats::json::FromString(R"({"__default__":[3],"other":[5]})"));
}

TEST(Simple, ArrayDefaultErrorUsesYamlException) {
    using Object = ns::ObjectWithConvertedArrayDefault;
    for (const auto* input : {"{}", "numbers: [-1]"}) {
        UEXPECT_THROW_MSG(
            formats::yaml::FromString(input).As<Object>(),
            formats::yaml::Exception,
            "negative array item"
        );
    }
}

TEST(Simple, RecursiveArrayDefault) {
    const ns::RecursiveObject object;
    ASSERT_EQ(object.next.size(), 1);
    EXPECT_TRUE(object.next.front().next.empty());
    EXPECT_EQ(formats::json::MakeObject().As<ns::RecursiveObject>(), object);
}

TEST(Simple, ArrayDefaultWithElementConvertibleFromArray) {
    const ns::ObjectWithRecursiveArrayItems object;
    EXPECT_EQ(object.numbers, (std::vector{my::RecursiveArrayItem{1}, my::RecursiveArrayItem{2}}));
}

TEST(Simple, DefaultArrayRefs) {
    const ns::ObjectWithDefaultArrayRefs defaults;
    EXPECT_EQ(defaults.numbers, (std::vector{1, 2}));
    EXPECT_EQ(*defaults.indirect, defaults.numbers);
    EXPECT_EQ(formats::json::MakeObject().As<ns::ObjectWithDefaultArrayRefs>(), defaults);
    EXPECT_EQ(CallSaxParser<ns::ObjectWithDefaultArrayRefs>("{}"), defaults);

    const auto json =
        formats::json::MakeObject("numbers", formats::json::MakeArray(9), "indirect", formats::json::MakeArray());
    const auto dom = json.As<ns::ObjectWithDefaultArrayRefs>();
    EXPECT_EQ(dom.numbers, (std::vector{9}));
    EXPECT_TRUE(dom.indirect->empty());
    EXPECT_EQ(CallSaxParser<ns::ObjectWithDefaultArrayRefs>(ToString(json)), dom);
}

TEST(Simple, IntegerMinimum) {
    auto json = formats::json::MakeObject("int3", 1, "int", -10);
    UEXPECT_THROW_MSG(
        json.As<ns::SimpleObject>(),
        chaotic::Error<formats::json::Value>,
        "Error at path 'int': Invalid value, minimum=-1, given=-10"
    );
}

TEST(Simple, IntegerMaximum) {
    auto json = formats::json::MakeObject("int3", 1, "int", 11);
    UEXPECT_THROW_MSG(
        json.As<ns::SimpleObject>(),
        chaotic::Error<formats::json::Value>,
        "Error at path 'int': Invalid value, maximum=10, given=11"
    );
}

TEST(Simple, ObjectDefault) {
    auto json = formats::json::MakeObject("int3", 1);
    auto obj = json.As<ns::SimpleObject>();
    EXPECT_EQ(obj.int_, 1);
    EXPECT_EQ(TestToJsonString(obj), TestDomSerializer(obj));
}

TEST(Simple, ObjectRequired) {
    auto json = formats::json::MakeObject();
    UEXPECT_THROW_MSG(
        json.As<ns::SimpleObject>(),
        formats::json::MemberMissingException,
        "Error at path 'int3': Field is missing"
    );
}

TEST(Simple, IntegerFormat) {
    static_assert(std::is_same_v<decltype(ns::SimpleObject::integer), std::optional<int>>);
    static_assert(std::is_same_v<decltype(ns::SimpleObject::int_), std::int32_t>);
    static_assert(std::is_same_v<decltype(ns::SimpleObject::int3), std::int64_t>);
}

TEST(Simple, ObjectWithRefType) {
    auto json = formats::json::MakeObject("integer", 0);
    UEXPECT_THROW_MSG(
        json.As<ns::ObjectWithRef>(),
        chaotic::Error<formats::json::Value>,
        "Error at path 'integer': Invalid value, minimum=1, given=0"
    );
}

TEST(Simple, SaxErrorPathIncludesNestedField) {
    for (const auto* input : {R"({"object":{"integer":1}})", R"({"object":{"int3":"wrong"}})"}) {
        SCOPED_TRACE(input);
        try {
            FromJsonString(input, formats::parse::To<ns::ObjectWithRef>{});
            FAIL() << "Expected a parse error";
        } catch (const formats::json::parser::ParseError& error) {
            EXPECT_EQ(error.GetPath(), "object.int3");
        }
    }
}

TEST(Simple, ObjectTypes) {
    auto json = formats::json::MakeObject(
        "integer",
        1,
        "boolean",
        true,
        "number",
        1.1,
        "string",
        "foo",
        "string-enum",
        "1",
        "object",
        formats::json::MakeObject(),
        "array",
        formats::json::MakeArray(1)
    );
    auto obj = json.As<ns::ObjectTypes>();
    EXPECT_EQ(
        obj,
        (ns::ObjectTypes{true, 1, 1.1, "foo", ns::ObjectTypes::Object{}, {1}, {}, ns::ObjectTypes::String_Enum::kX1})
    );
    EXPECT_EQ(TestToJsonString(obj), json);

    EXPECT_EQ(TestDomSerializer(obj), json);
}

TEST(Simple, ObjectWithAdditionalPropertiesInt) {
    auto json = formats::json::MakeObject("one", 1, "two", 2, "three", 3);
    auto obj = json.As<ns::ObjectWithAdditionalPropertiesInt>();

    EXPECT_EQ(obj.one, 1);
    EXPECT_EQ(obj.extra, (std::unordered_map<std::string, int>{{"two", 2}, {"three", 3}}));
    EXPECT_EQ(TestToJsonString(obj), json);

    EXPECT_EQ(TestDomSerializer(obj), json);
    EXPECT_EQ(TestToJsonString(obj), TestDomSerializer(obj));
}

TEST(Simple, ParseObjectWithAdditionalPropertiesIntFromYaml) {
    auto yaml = formats::yaml::FromString(R"(
one: 1
two: 2
three: 3
    )");
    auto obj = yaml.As<ns::ObjectWithAdditionalPropertiesInt>();

    EXPECT_EQ(obj.one, 1);
    EXPECT_EQ(obj.extra, (std::unordered_map<std::string, int>{{"two", 2}, {"three", 3}}));
}

TEST(Simple, ObjectWithAdditionalPropertiesIntMinimum) {
    auto json = formats::json::MakeObject("one", 1, "two", 1);
    UEXPECT_THROW_MSG(
        json.As<ns::ObjectWithAdditionalPropertiesInt>(),
        chaotic::Error<formats::json::Value>,
        "Error at path 'two': Invalid value, minimum=2, given=1"
    );
}

TEST(Simple, ObjectWithAdditionalPropertiesIntSax) {
    auto json = formats::json::MakeObject("one", 1, "two", 2, "three", 3);
    auto obj = CallSaxParser<ns::ObjectWithAdditionalPropertiesInt>(ToString(json));

    EXPECT_EQ(obj.one, 1);
    EXPECT_EQ(obj.extra, (std::unordered_map<std::string, int>{{"two", 2}, {"three", 3}}));
    EXPECT_EQ(TestToJsonString(obj), json);

    EXPECT_EQ(TestDomSerializer(obj), json);
}

TEST(Simple, ObjectWithAdditionalPropertiesDefault) {
    auto json = formats::json::MakeObject("one", 1, "two", 2, "three", 3, "object", formats::json::MakeObject());
    auto obj = json.As<ns::ObjectDefaultAdditionalProperties>();

    EXPECT_EQ(obj.one, 1);

    ns::ObjectDefaultAdditionalProperties test;
    test.one = 1;
    EXPECT_EQ(obj, test);
}

TEST(Simple, ObjectWithAdditionalPropertiesTrue) {
    auto json = formats::json::MakeObject("one", 1, "two", 2, "three", 3, "object", formats::json::MakeObject());
    auto obj = json.As<ns::ObjectWithAdditionalPropertiesTrue>();

    EXPECT_EQ(obj.one, 1);
    EXPECT_EQ(obj.extra, formats::json::MakeObject("two", 2, "three", 3, "object", formats::json::MakeObject()));
    EXPECT_EQ(TestToJsonString(obj), json);

    EXPECT_EQ(TestDomSerializer(obj), json);
}

TEST(Simple, ParseObjectWithAdditionalPropertiesTrueFromYaml) {
    auto yaml = formats::yaml::FromString(R"(
one: 1
two: 2
three: 3
object: {}
        )");
    auto obj = yaml.As<ns::ObjectWithAdditionalPropertiesTrue>();

    EXPECT_EQ(obj.one, 1);
    EXPECT_EQ(obj.extra, formats::json::MakeObject("two", 2, "three", 3, "object", formats::json::MakeObject()));
    EXPECT_EQ(TestToJsonString(obj), TestDomSerializer(obj));
}

TEST(Simple, ObjectWithAdditionalPropertiesTrueSax) {
    auto json = formats::json::MakeObject("one", 1, "two", 2, "three", 3, "object", formats::json::MakeObject());
    auto obj = CallSaxParser<ns::ObjectWithAdditionalPropertiesTrue>(ToString(json));

    EXPECT_EQ(obj.one, 1);
    EXPECT_EQ(obj.extra, formats::json::MakeObject("two", 2, "three", 3, "object", formats::json::MakeObject()));
    EXPECT_EQ(TestToJsonString(obj), json);

    EXPECT_EQ(TestDomSerializer(obj), json);
}

TEST(Simple, ObjectExtraMemberFalse) {
    auto json = formats::json::MakeObject("one", 1, "two", 2, "three", 3, "object", formats::json::MakeObject());
    auto obj = json.As<ns::ObjectWithAdditionalPropertiesTrueExtraMemberFalse>();

    EXPECT_EQ(obj.one, 1);

    EXPECT_EQ(TestDomSerializer(obj), formats::json::MakeObject("one", 1));
    EXPECT_EQ(TestToJsonString(obj), TestDomSerializer(obj));
}

TEST(Simple, ObjectExtraMemberFalseSax) {
    auto json = formats::json::MakeObject("one", 1, "two", 2, "three", 3, "object", formats::json::MakeObject());
    auto obj = CallSaxParser<ns::ObjectWithAdditionalPropertiesTrueExtraMemberFalse>(ToString(json));

    EXPECT_EQ(obj.one, 1);
    EXPECT_EQ(TestToJsonString(obj), TestDomSerializer(obj));
}

TEST(Simple, ObjectWithAdditionalPropertiesFalseStrict) {
    auto json = formats::json::MakeObject("foo", 1, "bar", 2);
    UEXPECT_THROW_MSG(
        json.As<ns::ObjectWithAdditionalPropertiesFalseStrict>(),
        chaotic::Error<formats::json::Value>,
        "Unknown property 'bar'"
    );
}

TEST(Simple, ObjectWithAdditionalPropertiesFalseStrictSax) {
    auto json = formats::json::MakeObject("foo", 1, "bar", 2);
    UEXPECT_THROW_MSG(
        CallSaxParser<ns::ObjectWithAdditionalPropertiesFalseStrict>(ToString(json)),
        formats::json::parser::ParseError,
        "Parse error at pos 14, path 'bar': unknown field 'bar' for type "
        "'ns::ObjectWithAdditionalPropertiesFalseStrict', the latest token was ,\"bar\""
    );
}

TEST(Simple, IntegerEnum) {
    auto json = formats::json::MakeObject("one", 1);
    auto obj = json["one"].As<ns::IntegerEnum>();

    EXPECT_EQ(obj, ns::IntegerEnum::k1);
    EXPECT_EQ(TestWriteToStream(obj), json["one"]);

    EXPECT_EQ(TestDomSerializer(obj), json["one"]);

    auto json2 = formats::json::MakeObject("one", 5);
    UEXPECT_THROW_MSG(
        json2["one"].As<ns::IntegerEnum>(),
        chaotic::Error<formats::json::Value>,
        "Error at path 'one': Invalid enum value (5), expected one of: '1', '2', '3'"
    );

    EXPECT_EQ(std::size(ns::kIntegerEnumValues), 3);

    const ns::IntegerEnum values[] = {ns::IntegerEnum::k1, ns::IntegerEnum::k2, ns::IntegerEnum::k3};
    std::size_t index = 0;
    for (const auto& value : ns::kIntegerEnumValues) {
        EXPECT_EQ(value, values[index]);
        EXPECT_EQ(chaotic::ConvertTo<ns::IntegerEnum>(value), value);
        EXPECT_EQ(chaotic::ConvertTo<ns::IntegerEnum>(static_cast<std::int64_t>(value)), value);
        EXPECT_EQ(Convert(static_cast<std::int64_t>(value), chaotic::convert::To<ns::IntegerEnum>{}), value);
        EXPECT_EQ(TryConvert(static_cast<std::int64_t>(value), chaotic::convert::To<ns::IntegerEnum>{}), value);

        ++index;
    }
}

TEST(Simple, IntegerEnumSax) {
    auto obj = CallSaxParser<ns::IntegerEnum>("1");
    EXPECT_EQ(obj, ns::IntegerEnum::k1);

    EXPECT_EQ(TestDomSerializer(obj).As<int>(), 1);
    EXPECT_EQ(TestWriteToStream(obj), TestDomSerializer(obj));

    auto json2 = formats::json::MakeObject("one", 5);
    UEXPECT_THROW_MSG(
        CallSaxParser<ns::IntegerEnum>("5"),
        formats::json::parser::ParseError,
        "Parse error at pos 1, path '': Invalid enum value (5), expected one of: '1', '2', '3', the latest token was 5"
    );
}

TEST(Simple, StringEnum) {
    auto json = formats::json::MakeObject("one", "foo");
    auto obj = json["one"].As<ns::StringEnum>();
    EXPECT_EQ(obj, ns::StringEnum::kFoo);
    EXPECT_EQ(TestWriteToStream(obj), json["one"]);

    EXPECT_EQ(TestDomSerializer(obj), json["one"]);

    auto json2 = formats::json::MakeObject("one", "zoo");
    UEXPECT_THROW_MSG(
        json2["one"].As<ns::StringEnum>(),
        chaotic::Error<formats::json::Value>,
        "Error at path 'one': Invalid enum value (zoo), expected one of: 'foo', 'bar', 'some!thing'"
    );

    EXPECT_EQ("foo", ToString(ns::StringEnum::kFoo));
    EXPECT_EQ("bar", ToString(ns::StringEnum::kBar));
    EXPECT_EQ("some!thing", ToString(ns::StringEnum::kSomeThing));

    EXPECT_EQ(TryConvert("foo", chaotic::convert::To<ns::StringEnum>{}), ns::StringEnum::kFoo);
    EXPECT_EQ(TryConvert("bar", chaotic::convert::To<ns::StringEnum>{}), ns::StringEnum::kBar);
    EXPECT_EQ(TryConvert("some!thing", chaotic::convert::To<ns::StringEnum>{}), ns::StringEnum::kSomeThing);
    EXPECT_FALSE(TryConvert("invalid", chaotic::convert::To<ns::StringEnum>{}));

    EXPECT_EQ(chaotic::ConvertTo<ns::StringEnum>("foo"), ns::StringEnum::kFoo);
    EXPECT_EQ(chaotic::ConvertTo<ns::StringEnum>("bar"), ns::StringEnum::kBar);
    EXPECT_EQ(chaotic::ConvertTo<ns::StringEnum>("some!thing"), ns::StringEnum::kSomeThing);

    EXPECT_EQ(Convert("foo", chaotic::convert::To<ns::StringEnum>{}), ns::StringEnum::kFoo);
    UEXPECT_THROW_MSG(
        Convert("zoo", chaotic::convert::To<ns::StringEnum>{}),
        std::runtime_error,
        "Invalid enum value (zoo), expected one of: 'foo', 'bar', 'some!thing'"
    );

    EXPECT_EQ(Parse("foo", formats::parse::To<ns::StringEnum>{}), ns::StringEnum::kFoo);
    UEXPECT_THROW_MSG(
        Parse("zoo", formats::parse::To<ns::StringEnum>{}),
        std::runtime_error,
        "Invalid enum value (zoo), expected one of: 'foo', 'bar', 'some!thing'"
    );

    EXPECT_EQ(std::size(ns::kStringEnumValues), 3);

    const ns::StringEnum values[] = {ns::StringEnum::kFoo, ns::StringEnum::kBar, ns::StringEnum::kSomeThing};
    std::size_t index = 0;
    for (const auto& value : ns::kStringEnumValues) {
        EXPECT_EQ(value, values[index]);
        ++index;
    }
}

TEST(Simple, StringEnumSax) {
    auto obj = CallSaxParser<ns::StringEnum>("\"foo\"");
    EXPECT_EQ(obj, ns::StringEnum::kFoo);

    EXPECT_EQ(TestDomSerializer(obj).As<std::string>(), "foo");
    EXPECT_EQ(TestWriteToStream(obj), TestDomSerializer(obj));

    UEXPECT_THROW_MSG(
        CallSaxParser<ns::StringEnum>("\"zoo\""),
        formats::json::parser::ParseError,
        "Parse error at pos 5, path '': Invalid enum value (zoo), expected one of: 'foo', 'bar', 'some!thing', the "
        "latest token was \"zoo\""
    );
}

TEST(Simple, StringEnumPgInteraction) {
    auto str = ToString(ns::StringEnum::kFoo);
    static_assert(
        std::is_same_v<decltype(str), std::string>,
        "storages::postgres::io::Codegen requires ToString(enum) that returns a string"
    );
    EXPECT_EQ(str, "foo");

    auto result = Parse("foo", formats::parse::To<ns::StringEnum>{});
    static_assert(
        std::is_same_v<decltype(result), ns::StringEnum>,
        "storages::postgres::io::Codegen requires Parse(string_view, To<E>) that returns an enum E"
    );
    EXPECT_EQ(result, ns::StringEnum::kFoo);
}

TEST(Simple, HyphenField) {
    const ns::ObjectWithHyphenField obj;
    EXPECT_EQ(obj.foo_field, std::nullopt);
    EXPECT_EQ(TestToJsonString(obj), TestDomSerializer(obj));
}

TEST(Simple, RequiredNullableType) {
    ns::ObjectWithNullable obj;
    static_assert(std::is_same_v<decltype(obj.foo), std::optional<int>>);
}

TEST(Simple, RequiredNullableExists) {
    auto json = formats::json::MakeObject("foo", 1);
    auto obj = json.As<ns::ObjectWithNullable>();

    EXPECT_EQ(obj.foo, 1);
    EXPECT_EQ(TestToJsonString(obj), json);

    EXPECT_EQ(TestDomSerializer(obj), json);
}

TEST(Simple, RequiredNullableNull) {
    auto json = formats::json::MakeObject("foo", nullptr);
    auto obj = json.As<ns::ObjectWithNullable>();

    EXPECT_EQ(obj.foo, std::nullopt);
    EXPECT_EQ(TestToJsonString(obj), TestDomSerializer(obj));
}

TEST(Simple, RequiredNullableMissing) {
    auto json = formats::json::MakeObject();
    auto obj = json.As<ns::ObjectWithNullable>();

    EXPECT_EQ(obj.foo, std::nullopt);
    EXPECT_EQ(TestToJsonString(obj), json);

    EXPECT_EQ(TestDomSerializer(obj), json);
}

TEST(Simple, ScalarExtrasOverwriteKnownMember) {
    ns::ObjectWithAdditionalPropertiesTrue input;
    input.one = 42;
    input.extra = formats::json::MakeObject("one", "old");
    const auto result = TestDomSerializer(input);
    EXPECT_EQ(result.GetSize(), 1);
    EXPECT_EQ(result["one"].As<int>(), 42);
}

TEST(Simple, TypedScalarExtrasOverwriteKnownMember) {
    ns::ObjectWithAdditionalPropertiesInt input;
    input.one = 7;
    input.extra = {{"one", 42}, {"other", 43}};
    const auto result = TestDomSerializer(input);
    EXPECT_EQ(result.GetSize(), 2);
    EXPECT_EQ(result["one"].As<int>(), 7);
    EXPECT_EQ(result["other"].As<int>(), 43);
}

USERVER_NAMESPACE_END
