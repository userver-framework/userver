#include <schemas/open_enum.hpp>
#include <schemas/open_enum_sax_parsers.hpp>

#include <exception>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include <userver/chaotic/convert.hpp>
#include <userver/formats/json/inline.hpp>
#include <userver/formats/yaml/serialize.hpp>
#include <userver/utest/assert_macros.hpp>
#include <userver/utils/box.hpp>
#include <userver/utils/string_literal.hpp>

#include "helper.hpp"

USERVER_NAMESPACE_BEGIN

TEST(OpenEnum, WireValueRoundTrip) {
    using T = utils::OpenEnum<ns::Substrategy>;
    static_assert(!std::is_convertible_v<T, T::Known>);
    EXPECT_EQ(T{T::Known::kOrder}.RawCopy(), "order");

    /// [open enum parse]
    const auto shipment = formats::json::FromString(R"("shipment")").As<utils::OpenEnum<ns::Substrategy>>();
    EXPECT_EQ(shipment.TryKnown(), ns::Substrategy::kShipment);

    const auto input = formats::json::FromString(R"("future_value")");
    const auto future = input.As<utils::OpenEnum<ns::Substrategy>>();
    EXPECT_FALSE(future.TryKnown());
    EXPECT_EQ(future.RawView(), "future_value");
    EXPECT_EQ(formats::json::ValueBuilder(future).ExtractValue(), input);
    /// [open enum parse]

    for (const std::string raw : {"future_value", "будущее", ""}) {
        const auto json = formats::json::ValueBuilder(raw).ExtractValue();
        const auto value = json.As<T>();
        EXPECT_FALSE(value.TryKnown());
        EXPECT_EQ(value.RawView(), raw);
        EXPECT_TRUE(formats::parse::MayParseAs<T>(json));
        EXPECT_EQ(CallSaxParser<T>(ToString(json)), value);
        EXPECT_EQ(TestDomSerializer(value), json);
        EXPECT_EQ(TestWriteToStream(value), json);
        EXPECT_EQ(formats::yaml::FromString(ToString(json)).As<T>(), value);
    }
    const auto embedded_nul = formats::json::FromString(R"("order\u0000future")");
    const auto parsed = CallSaxParser<T>(ToString(embedded_nul));
    EXPECT_FALSE(parsed.TryKnown());
    EXPECT_EQ(parsed, embedded_nul.As<T>());
    EXPECT_EQ(TestDomSerializer(parsed), embedded_nul);
    EXPECT_EQ(TestWriteToStream(parsed), embedded_nul);

    for (const auto raw : {"42", "false", "{}", "[]", "null"}) {
        const auto json = formats::json::FromString(raw);
        EXPECT_FALSE(formats::parse::MayParseAs<T>(json));
        EXPECT_THROW(json.As<T>(), std::exception);
        EXPECT_THROW(CallSaxParser<T>(raw), std::exception);
    }
}

TEST(OpenEnum, KnownEnumUsesTheOrdinaryEnumApi) {
    using Known = ns::Substrategy;
    static_assert(std::is_enum_v<Known>);
    const auto json = formats::json::FromString(R"("order")");
    EXPECT_EQ(json.As<Known>(), Known::kOrder);
    EXPECT_EQ(CallSaxParser<Known>(R"("order")"), Known::kOrder);
    EXPECT_EQ(TestDomSerializer(Known::kOrder), json);
    EXPECT_EQ(TestWriteToStream(Known::kOrder), json);
    static_assert(std::is_same_v<decltype(ToStringView(Known::kOrder)), utils::StringLiteral>);
    EXPECT_EQ(ToStringView(Known::kOrder), "order");
    EXPECT_EQ(fmt::format("{}", Known::kOrder), "order");
    static_assert(std::is_same_v<decltype(ToStringView(ns::NumericStatus::kFailed)), utils::StringLiteral>);
    EXPECT_EQ(ToStringView(ns::NumericStatus::kFailed), "-2");
    EXPECT_EQ(ToStringView(ns::NumericStatus::kReady), "17");
    EXPECT_THROW(formats::json::FromString(R"("future_value")").As<Known>(), std::exception);
}

TEST(OpenEnum, SchemaAlias) {
    static_assert(std::is_same_v<ns::SubstrategyAlias, ns::Substrategy>);
    using Alias = utils::OpenEnum<ns::SubstrategyAlias>;
    static_assert(std::is_same_v<ns::BoxedSubstrategy, utils::Box<Alias>>);
    static_assert(std::is_same_v<ns::CustomSubstrategyAlias, my::CustomString>);
    EXPECT_EQ(formats::json::FromString(R"("order")").As<Alias>().TryKnown(), Alias::Known::kOrder);
    EXPECT_EQ(CallSaxParser<Alias>(R"("future")").RawCopy(), "future");
}

TEST(OpenEnum, ArrayDefaultPreservesKnownAndUnknownValues) {
    constexpr auto raw = R"({"unique":[],"hashed":[]})";
    const auto value = formats::json::FromString(raw).As<ns::OpenCollections>();
    EXPECT_EQ(value, CallSaxParser<ns::OpenCollections>(raw));
    ASSERT_EQ(value.defaulted.size(), 2);
    EXPECT_EQ(value.defaulted[0].TryKnown(), ns::Substrategy::kOrder);
    EXPECT_FALSE(value.defaulted[1].TryKnown());
    EXPECT_EQ(value.defaulted[1].RawView(), "future");
}

TEST(OpenEnum, UniqueAndHashedArrayItems) {
    using T = utils::OpenEnum<ns::Substrategy>;
    const auto json = formats::json::FromString(
        R"({"unique":["order","future","future\u0000more"],"hashed":["future","future","order"]})"
    );
    const auto value = json.As<ns::OpenCollections>();
    EXPECT_EQ(value, CallSaxParser<ns::OpenCollections>(ToString(json)));
    ASSERT_EQ(value.unique.size(), 3);
    EXPECT_NE(value.unique[1], value.unique[2]);
    EXPECT_EQ(value.hashed.size(), 2);
    EXPECT_TRUE(value.hashed.contains(T{T::Known::kOrder}));
    EXPECT_TRUE(value.hashed.contains(T{std::string{"future"}}));
    const auto duplicate = R"({"unique":["future","order","future"],"hashed":[]})";
    EXPECT_THROW(formats::json::FromString(duplicate).As<ns::OpenCollections>(), std::exception);
    EXPECT_THROW(CallSaxParser<ns::OpenCollections>(duplicate), std::exception);
}

TEST(OpenEnum, RawStringOwnership) {
    using T = utils::OpenEnum<ns::Substrategy>;
    static_assert(std::is_nothrow_constructible_v<T, std::string>);
    T value{std::string{"future_value"}};
    static_assert(!noexcept(std::move(value).RawCopy()));
    const auto copy = value.RawCopy();
    EXPECT_EQ(value.RawView(), copy);
    EXPECT_EQ(fmt::format("{}", value), copy);
    EXPECT_EQ(std::move(value).RawCopy(), copy);
}

TEST(OpenEnum, CustomStringType) {
    for (const auto raw : {"order", "future_value"}) {
        const auto json = formats::json::MakeObject("value", raw);
        const auto event = json.As<ns::OpenCustomEvent>();
        ASSERT_TRUE(event.value);
        EXPECT_EQ(event.value->s, raw);
        EXPECT_EQ(CallSaxParser<ns::OpenCustomEvent>(ToString(json)), event);
        EXPECT_EQ(TestDomSerializer(event), json);
        EXPECT_EQ(TestWriteToStream(event), json);
    }
    const auto null = formats::json::FromString(R"({"value":null})");
    const auto event = null.As<ns::OpenCustomEvent>();
    EXPECT_FALSE(event.value);
    EXPECT_EQ(CallSaxParser<ns::OpenCustomEvent>(ToString(null)), event);
    EXPECT_FALSE(TestWriteToStream(event).HasMember("value"));
}

TEST(OpenEnum, ReferencedValuesInArray) {
    constexpr auto raw = R"({"value":"future_value","history":["order","future_value"]})";
    const auto event = CallSaxParser<ns::OpenEvent>(raw);
    EXPECT_EQ(TestDomSerializer(event), formats::json::FromString(raw));
    EXPECT_EQ(event.value.RawView(), "future_value");
    ASSERT_TRUE(event.history);
    EXPECT_EQ(event.history->at(0).TryKnown(), ns::Substrategy::kOrder);
    EXPECT_FALSE(event.history->at(1).TryKnown());
}

TEST(OpenEnum, CustomStringDefault) {
    const auto value = CallSaxParser<ns::OpenCustomDefault>("{}");
    EXPECT_EQ(value.value.s, "order");
    EXPECT_EQ(value, formats::json::FromString("{}").As<ns::OpenCustomDefault>());
    EXPECT_EQ(CallSaxParser<ns::OpenCustomDefault>(R"({"value":"future"})").value.s, "future");
}

TEST(OpenEnum, MissingAndNullMatchClosedEnums) {
    for (const auto* raw :
         {R"({"kind":"order","defaulted":"order"})",
          R"({"kind":"order","nullable":null,"optional":null,"defaulted":"order"})"})
    {
        SCOPED_TRACE(raw);
        const auto json = formats::json::FromString(raw);
        const auto closed = json.As<ns::ClosedPresence>();
        EXPECT_EQ(CallSaxParser<ns::ClosedPresence>(raw), closed);
        EXPECT_TRUE(formats::parse::MayParseAs<ns::OpenPresence>(json));
        const auto open = json.As<ns::OpenPresence>();
        EXPECT_EQ(CallSaxParser<ns::OpenPresence>(raw), open);
        EXPECT_EQ(TestDomSerializer(open), TestDomSerializer(closed));
        EXPECT_EQ(TestWriteToStream(open), TestWriteToStream(closed));
        EXPECT_FALSE(open.optional);
        EXPECT_FALSE(open.nullable);
    }
}

TEST(OpenEnum, RequiredRefMatchesClosedEnums) {
    for (const auto* raw : {R"({})", R"({"kind":null})"}) {
        SCOPED_TRACE(raw);
        const auto json = formats::json::FromString(raw);
        EXPECT_FALSE(formats::parse::MayParseAs<ns::ClosedPresence>(json));
        EXPECT_FALSE(formats::parse::MayParseAs<ns::OpenPresence>(json));
        EXPECT_THROW(json.As<ns::ClosedPresence>(), std::exception);
        EXPECT_THROW(json.As<ns::OpenPresence>(), std::exception);
        EXPECT_THROW(CallSaxParser<ns::ClosedPresence>(raw), std::exception);
        EXPECT_THROW(CallSaxParser<ns::OpenPresence>(raw), std::exception);
    }
}

TEST(OpenEnum, NullableDefaultAppliesOnlyToMissingField) {
    using T = ns::OpenNullableDefault;
    using Kind = utils::OpenEnum<T::Kind>;
    const auto check = [](std::string_view raw, const std::optional<Kind>& expected) {
        SCOPED_TRACE(raw);
        EXPECT_EQ(formats::json::FromString(raw).As<T>().kind, expected);
        EXPECT_EQ(CallSaxParser<T>(raw).kind, expected);
    };

    check("{}", Kind::Known::kOrder);
    check(R"({"kind":null})", std::nullopt);
    check(R"({"kind":"future"})", Kind{"future"});
}

TEST(OpenEnum, NullWithDefaultMatchesClosedEnums) {
    constexpr auto raw = R"({"kind":"order","defaulted":null})";
    const auto json = formats::json::FromString(raw);
    const auto closed = json.As<ns::ClosedPresence>();
    const auto open = json.As<ns::OpenPresence>();
    EXPECT_TRUE(formats::parse::MayParseAs<ns::OpenPresence>(json));
    EXPECT_EQ(open.defaulted, ns::OpenPresence{}.defaulted);
    EXPECT_EQ(closed.defaulted, ns::ClosedPresence{}.defaulted);
    EXPECT_THROW(CallSaxParser<ns::ClosedPresence>(raw), std::exception);
    EXPECT_THROW(CallSaxParser<ns::OpenPresence>(raw), std::exception);
}

TEST(OpenEnum, IndirectReference) {
    using T = ns::OpenPresence;
    constexpr auto raw = R"({"kind":"order","nullable":null,"indirect":"future"})";
    const auto value = CallSaxParser<T>(raw);
    ASSERT_TRUE(value.indirect);
    EXPECT_EQ((**value.indirect).RawView(), "future");
    EXPECT_EQ(value, formats::json::FromString(raw).As<T>());
    constexpr auto null = R"({"kind":"order","indirect":null})";
    EXPECT_THROW(CallSaxParser<ns::ClosedPresence>(null), std::exception);
    EXPECT_THROW(CallSaxParser<T>(null), std::exception);
}

TEST(OpenEnum, FieldPresence) {
    using T = ns::OpenPresence;
    using namespace std::string_view_literals;
    using Defaulted = utils::OpenEnum<T::Defaulted>;
    for (const auto raw : {"order\0part"sv, "\x01"sv}) {
        const auto json = formats::json::ValueBuilder(raw).ExtractValue();
        const auto declared = CallSaxParser<Defaulted>(ToString(json));
        ASSERT_TRUE(declared.TryKnown());
        EXPECT_EQ(Defaulted{*declared.TryKnown()}.RawCopy(), raw);
        EXPECT_EQ(fmt::format("{}", *declared.TryKnown()), raw);
    }
    for (const auto* input :
         {R"({"kind":"order","nullable":42})",
          R"({"kind":"order","nullable":null,"optional":false})",
          R"({"kind":"order","nullable":null,"defaulted":[]})"})
    {
        const auto json = formats::json::FromString(input);
        EXPECT_FALSE(formats::parse::MayParseAs<T>(json)) << input;
        EXPECT_THROW(json.As<T>(), std::exception) << input;
        EXPECT_THROW(CallSaxParser<T>(input), std::exception) << input;
    }
    for (const auto* input :
         {R"({"kind":"future_value","nullable":"order"})",
          R"({"kind":"order","nullable":"","optional":"новое"})",
          R"({"kind":"order","nullable":"новое","optional":"future_value"})"})
    {
        const auto json = formats::json::FromString(input);
        EXPECT_TRUE(formats::parse::MayParseAs<T>(json));
        const auto value = json.As<T>();
        EXPECT_EQ(value, CallSaxParser<T>(input));
        EXPECT_EQ(value.defaulted.RawView(), "future\0default"sv);
        const auto output = TestDomSerializer(value);
        EXPECT_EQ(output["nullable"], json["nullable"]);
        EXPECT_EQ(output, TestWriteToStream(value));
        EXPECT_EQ(output.As<T>(), value);
    }
}

TEST(OpenEnum, DisabledFlagKeepsClosedAndFallbackBehavior) {
    constexpr auto raw = R"("future")";
    const auto json = formats::json::FromString(raw);
    EXPECT_THROW(json.As<ns::DisabledOpenEnum>(), std::exception);
    EXPECT_THROW(CallSaxParser<ns::DisabledOpenEnum>(raw), std::exception);
    EXPECT_EQ(json.As<ns::DisabledOpenWithFallback>(), ns::DisabledOpenWithFallback::kOther);
    EXPECT_EQ(CallSaxParser<ns::DisabledOpenWithFallback>(raw), ns::DisabledOpenWithFallback::kOther);
}

USERVER_NAMESPACE_END
