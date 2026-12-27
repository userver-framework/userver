#include <gmock/gmock.h>
#include <functional>
#include <initializer_list>
#include <string>
#include <vector>

#include <boost/container/flat_set.hpp>
#include <boost/container/static_vector.hpp>

#include <userver/utest/assert_macros.hpp>

#include <userver/formats/json/inline.hpp>
#include <userver/formats/json/value_builder.hpp>

#include <userver/chaotic/array.hpp>
#include <userver/chaotic/primitive.hpp>
#include <userver/chaotic/validators/min_items.hpp>
#include <userver/formats/json.hpp>
#include <userver/formats/parse/may_parse.hpp>
#include <userver/formats/serialize/common_containers.hpp>
#include <userver/formats/serialize/to.hpp>
#include <userver/formats/yaml.hpp>

#include <schemas/array.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

template <typename Value>
class BoundedArrayParsing : public ::testing::Test {};

using ArrayFormats = ::testing::Types<formats::json::Value, formats::yaml::Value>;
TYPED_TEST_SUITE(BoundedArrayParsing, ArrayFormats);

using BoundedIntSet = boost::container::flat_set<int, std::less<int>, boost::container::static_vector<int, 2>>;
using BoundedSetArray = chaotic::Array<chaotic::Primitive<int>, BoundedIntSet>;

TYPED_TEST(BoundedArrayParsing, DuplicateElementsFitCapacity) {
    const auto value = typename TypeParam::Builder{std::vector<int>{1, 2, 1, 2}}.ExtractValue();
    EXPECT_THAT(value.template As<BoundedSetArray>(), ::testing::ElementsAre(1, 2));
}

TYPED_TEST(BoundedArrayParsing, UniqueElementsExceedCapacity) {
    const auto value = typename TypeParam::Builder{std::vector<int>{1, 2, 3}}.ExtractValue();
    EXPECT_ANY_THROW(value.template As<BoundedSetArray>());
}

TEST(Array, MayParseAsArrayOrNull) {
    using IntArray = chaotic::Array<chaotic::Primitive<int>, std::vector<int>>;
    const auto json = formats::json::FromString(R"({"array":["unexpected"],"scalar":1,"null":null})");

    EXPECT_TRUE(formats::parse::MayParseAs<IntArray>(json["array"]));
    EXPECT_TRUE(formats::parse::MayParseAs<IntArray>(json["null"]));
    EXPECT_TRUE(json["null"].As<IntArray>().empty());
    EXPECT_FALSE(formats::parse::MayParseAs<IntArray>(json["scalar"]));
    EXPECT_FALSE(formats::parse::MayParseAs<IntArray>(json["missing"]));
}

TEST(Array, OfInt) {
    const auto json = formats::json::MakeArray("foo", "bar");
    using Arr = chaotic::Array<std::string, std::vector<std::string>>;
    const std::vector<std::string> x = json.As<Arr>();

    ASSERT_THAT(x, ::testing::ElementsAre("foo", "bar"));
}

TEST(Array, OfIntSerializer) {
    const auto json = formats::json::MakeArray("foo", "bar");
    using Arr = chaotic::Array<std::string, std::vector<std::string>>;
    const std::vector<std::string> x = json.As<Arr>();

    auto result = formats::json::ValueBuilder{Arr{json.As<Arr>()}}.ExtractValue();
    EXPECT_EQ(result, json);
}

TEST(Array, OfIntWithValidators) {
    const auto json = formats::json::MakeArray("foo", "bar");
    using Arr = chaotic::Array<std::string, std::vector<std::string>, chaotic::MinItems<2>>;
    const std::vector<std::string> x = json.As<Arr>();
    ASSERT_THAT(x, ::testing::ElementsAre("foo", "bar"));

    const auto json1 = formats::json::MakeArray("foo");
    UEXPECT_THROW_MSG(
        json1.As<Arr>(),
        chaotic::Error<formats::json::Value>,
        "Error at path '/': Too short array, minimum length=2, given=1"
    );
}

TEST(Array, OfIntWithValidatorsSerializer) {
    const auto json = formats::json::MakeArray("foo", "bar");
    using Arr = chaotic::Array<std::string, std::vector<std::string>, chaotic::MinItems<2>>;
    EXPECT_EQ(formats::json::ValueBuilder{Arr{json.As<Arr>()}}.ExtractValue(), json);
}

TEST(Array, OfArrayOfString) {
    const auto json = formats::json::MakeArray(formats::json::MakeArray("foo"));

    using Arr =
        chaotic::Array<chaotic::Array<std::string, std::vector<std::string>>, std::vector<std::vector<std::string>>>;
    const std::vector<std::vector<std::string>> x = json.As<Arr>();
}

TEST(Array, OfArrayOfStringSerializer) {
    const auto json = formats::json::MakeArray(formats::json::MakeArray("foo"));

    using Arr =
        chaotic::Array<chaotic::Array<std::string, std::vector<std::string>>, std::vector<std::vector<std::string>>>;
    EXPECT_EQ(formats::json::ValueBuilder{Arr{json.As<Arr>()}}.ExtractValue(), json);
}

TEST(Array, OfEmptyArraySerializer) {
    const auto json = formats::json::MakeArray();
    using Arr = chaotic::Array<std::string, std::vector<std::string>>;
    EXPECT_EQ(formats::json::ValueBuilder{Arr{json.As<Arr>()}}.ExtractValue(), json);
}

TEST(Array, FromObjectShouldThrow) {
    const auto json = formats::json::MakeObject("lat", 56.008889, "lon", 92.871944);
    using Arr = chaotic::Array<double, std::vector<double>>;

    UEXPECT_THROW_MSG(
        json.As<Arr>(),
        formats::json::TypeMismatchException,
        "Error at path '/': Wrong type. Expected: kArrayValue, actual: kObjectValue"
    );
}

TEST(Array, PrimitiveIntegers) {
    const std::vector<int> values{42, 43};
    using Descriptor = chaotic::Array<chaotic::Primitive<int>, std::vector<int>>;
    const auto result = formats::json::ValueBuilder{Descriptor{values}}.ExtractValue();
    EXPECT_EQ(result, formats::json::MakeArray(42, 43));
}

TEST(Array, PrimitiveBooleanProxies) {
    const std::vector<bool> values{true, false};
    using Descriptor = chaotic::Array<chaotic::Primitive<bool>, std::vector<bool>>;
    const auto result = formats::json::ValueBuilder{Descriptor{values}}.ExtractValue();
    EXPECT_EQ(result, formats::json::MakeArray(true, false));
}

TEST(Array, JsonValueBuilderDescriptor) {
    using Builder = formats::json::ValueBuilder;
    using Descriptor = chaotic::Array<Builder, std::vector<int>>;
    const std::vector<int> values{42};

    const auto result = Builder{Descriptor{values}}.ExtractValue();

    EXPECT_EQ(result, formats::json::MakeArray(42));
}

struct CustomItem {
    int number;
};

formats::json::Value
Serialize(const chaotic::Primitive<CustomItem>& item, formats::serialize::To<formats::json::Value>) {
    return formats::json::MakeObject("number", item.value.number);
}

TEST(Array, PrimitiveDescriptorUsesCustomSerializer) {
    using Descriptor = chaotic::Array<chaotic::Primitive<CustomItem>, std::vector<CustomItem>>;
    const std::vector<CustomItem> values{{42}};

    const auto result = formats::json::ValueBuilder{Descriptor{values}}.ExtractValue();

    EXPECT_EQ(result, formats::json::MakeArray(formats::json::MakeObject("number", 42)));
}

TEST(Array, PrimitiveJsonValueBuilders) {
    using Builder = formats::json::ValueBuilder;
    using Descriptor = chaotic::Array<chaotic::Primitive<Builder>, std::vector<Builder>>;
    std::vector<Builder> values;
    values.emplace_back(42);

    const auto result = Builder{Descriptor{values}}.ExtractValue();

    EXPECT_EQ(result, formats::json::MakeArray(42));
}

TEST(Array, PrimitiveInitializerListsSerializeAsNestedArrays) {
    using Item = std::initializer_list<int>;
    using Descriptor = chaotic::Array<chaotic::Primitive<Item>, std::vector<Item>>;
    const Item item{42, 43};
    const std::vector<Item> values{item};

    const auto result = formats::json::ValueBuilder{Descriptor{values}}.ExtractValue();

    EXPECT_EQ(result, formats::json::MakeArray(formats::json::MakeArray(42, 43)));
}

TEST(Array, PrimitiveReferencedObjects) {
    ns::ArrayStruct input;
    input.objects = ns::ObjectArray{{42}, {43}};
    const auto result = formats::json::ValueBuilder{input}.ExtractValue();
    EXPECT_EQ(
        result,
        formats::json::MakeObject(
            "objects",
            formats::json::MakeArray(formats::json::MakeObject("id", 42), formats::json::MakeObject("id", 43))
        )
    );
}

}  // namespace

USERVER_NAMESPACE_END
