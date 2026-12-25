#include <benchmark/benchmark.h>

#include <fmt/format.h>

#include <userver/formats/json/impl/simdjson_parsing_scope.hpp>
#include <userver/formats/json/inline.hpp>
#include <userver/formats/json/parser/parser.hpp>
#include <userver/formats/json/serialize.hpp>
#include <userver/formats/json/value_builder.hpp>
#include <userver/formats/parse/common_containers.hpp>
#include <userver/formats/serialize/common_containers.hpp>

USERVER_NAMESPACE_BEGIN

using formats::json::impl::ParsingBackend;

namespace {

std::string Build(size_t len) {
    std::string r = "[";
    for (size_t i = 0; i < len; i++) {
        if (i > 0) {
            r += ',';
        }
        r += '1';
    }
    r += ']';
    return r;
}

std::string BuildArray(size_t len) {
    std::string r = "[";
    for (size_t i = 0; i < len; i++) {
        if (i > 0) {
            r += ',';
        }
        r += Build(len);
    }
    r += ']';
    return r;
}

auto ParseDom(const formats::json::Value& value) { return value.As<std::vector<std::vector<int64_t>>>(); }

void JsonParseArrayDom(benchmark::State& state) {
    const auto input = BuildArray(state.range(0));
    for ([[maybe_unused]] auto _ : state) {
        auto json = formats::json::FromString(input);
        auto res = ParseDom(json);
        benchmark::DoNotOptimize(res);
    }
}
BENCHMARK(JsonParseArrayDom)->RangeMultiplier(4)->Range(1, 1024);

void JsonParseArraySax(benchmark::State& state) {
    const auto input = BuildArray(state.range(0));
    for ([[maybe_unused]] auto _ : state) {
        const std::vector<std::vector<int64_t>> result{};
        using Int64Parser = formats::json::parser::Int64Parser;
        Int64Parser int_parser;
        using ArrayParser = formats::json::parser::ArrayParser<int64_t, Int64Parser>;

        ArrayParser array_parser(int_parser);
        formats::json::parser::ArrayParser<std::vector<int64_t>, ArrayParser> parser(array_parser);
        parser.Reset();

        formats::json::parser::ParserState state;
        state.PushParser(parser);
        state.ProcessInput(input);
    }
}
BENCHMARK(JsonParseArraySax)->RangeMultiplier(4)->Range(1, 1024);

std::string BuildObject(size_t level) {
    if (level == 0) {
        return R"({"k": 123, "v": 1.11, "s": "some string"})";
    }

    auto subobj = BuildObject(level - 1);

    return fmt::format(R"({{"one": {}, "two": {}, "three": "string"}})", subobj, subobj);
}

void JsonParseValueDomWith(benchmark::State& state, ParsingBackend backend) {
    const formats::json::impl::SimdjsonParsingScope scope{backend};
    const auto input = BuildObject(state.range(0));
    for ([[maybe_unused]] auto _ : state) {
        auto res = formats::json::FromString(input);
        benchmark::DoNotOptimize(res);
    }
}

void JsonParseValueDom(benchmark::State& state) { JsonParseValueDomWith(state, ParsingBackend::kRapidJson); }
BENCHMARK(JsonParseValueDom)->RangeMultiplier(2)->Range(1, 16);

void JsonParseValueSimdjsonDom(benchmark::State& state) { JsonParseValueDomWith(state, ParsingBackend::kSimdjson); }
BENCHMARK(JsonParseValueSimdjsonDom)->RangeMultiplier(2)->Range(1, 16);

void JsonParseValueSax(benchmark::State& state) {
    const auto input = BuildObject(state.range(0));
    for ([[maybe_unused]] auto _ : state) {
        auto res =
            formats::json::parser::ParseToType<formats::json::Value, formats::json::parser::JsonValueParser>(input);
        benchmark::DoNotOptimize(res);
    }
}
BENCHMARK(JsonParseValueSax)->RangeMultiplier(2)->Range(1, 16);

struct SomeValue final {
    std::size_t value;

    bool operator==(const SomeValue& other) const { return value == other.value; }
};

SomeValue Parse(const formats::json::Value& value, formats::parse::To<SomeValue>) {
    [[maybe_unused]] const std::string we = formats::json::ToString(value);
    return {
        .value = value["value"].As<std::size_t>(0),
    };
}

formats::json::Value Serialize(const SomeValue& value, formats::serialize::To<formats::json::Value>) {
    return formats::json::MakeObject("no_value", value.value);
}

struct ObjValue final {
    SomeValue value;

    bool operator==(const ObjValue& other) const { return value == other.value; }
};

ObjValue Parse(const formats::json::Value& value, formats::parse::To<ObjValue>) {
    return {
        .value = value["obj"].As<SomeValue>(),
    };
}

formats::json::Value Serialize(const ObjValue& value, formats::serialize::To<formats::json::Value>) {
    formats::json::ValueBuilder builder;
    builder["obj"] = value.value;

    return builder.ExtractValue();
}

struct ArrayOfValues final {
    std::vector<ObjValue> values;
};

ArrayOfValues Parse(const formats::json::Value& value, formats::parse::To<ArrayOfValues>) {
    return {
        .values = value["data"].As<std::vector<ObjValue>>(),
    };
}

formats::json::Value Serialize(const ArrayOfValues& value, formats::serialize::To<formats::json::Value>) {
    formats::json::ValueBuilder builder;
    builder["data"] = value.values;

    return builder.ExtractValue();
}

struct Data final {
    ArrayOfValues values2;
    ArrayOfValues values1;

    bool operator==(const Data& other) const {
        return values1.values == other.values1.values && values2.values == other.values2.values;
    }
};

Data Parse(const formats::json::Value& value, formats::parse::To<Data>) {
    return {
        .values2 = value["values2"].As<ArrayOfValues>(),
        .values1 = value["values1"].As<ArrayOfValues>(),
    };
}

formats::json::Value Serialize(const Data& value, formats::serialize::To<formats::json::Value>) {
    formats::json::ValueBuilder builder;
    builder["values1"] = value.values1;
    builder["values2"] = value.values2;

    return builder.ExtractValue();
}

Data GenerateData(std::size_t entries) {
    Data result{};

    result.values1.values.reserve(entries);
    result.values2.values.reserve(entries);
    for (std::size_t i = 0; i < entries; ++i) {
        result.values1.values.push_back({i});
        result.values2.values.push_back({i});
    }

    return result;
}

void JsonParseValueDomLotsOfMissingKeys(benchmark::State& state) {
    const auto data = GenerateData(state.range(0));
    const auto json = formats::json::ValueBuilder{data}.ExtractValue();

    for ([[maybe_unused]] auto _ : state) {
        benchmark::DoNotOptimize(json.As<Data>());
    }
}

BENCHMARK(JsonParseValueDomLotsOfMissingKeys)->RangeMultiplier(2)->Range(1 << 7, 1 << 14);

std::string BuildArrayOfNumbers(std::size_t size) {
    const std::string number = "56.411117000000004";
    std::string result = "[";
    for (std::size_t i = 0; i < size; ++i) {
        if (i != 0) {
            result += ", ";
        }
        result += number;
    }
    result += "]";
    return result;
}

void JsonParseNumbersDom(benchmark::State& state) {
    const auto input = BuildArrayOfNumbers(state.range(0));
    for ([[maybe_unused]] auto _ : state) {
        auto res = formats::json::FromString(input).As<std::vector<double>>();
        benchmark::DoNotOptimize(res);
    }
}
BENCHMARK(JsonParseNumbersDom)->RangeMultiplier(2)->Range(1, 16);

template <ParsingBackend Backend>
void JsonParseNumberArrayToValue(benchmark::State& state) {
    const formats::json::impl::SimdjsonParsingScope scope{Backend};
    const auto input = BuildArrayOfNumbers(state.range(0));
    for ([[maybe_unused]] auto _ : state) {
        auto result = formats::json::FromString(input);
        benchmark::DoNotOptimize(result);
    }
}
BENCHMARK_TEMPLATE(JsonParseNumberArrayToValue, ParsingBackend::kRapidJson)->RangeMultiplier(4)->Range(1, 1024);
BENCHMARK_TEMPLATE(JsonParseNumberArrayToValue, ParsingBackend::kSimdjson)->RangeMultiplier(4)->Range(1, 1024);

void JsonParseNumbersSaxWith(benchmark::State& state, ParsingBackend backend) {
    const formats::json::impl::SimdjsonParsingScope scope{backend};
    const auto input = BuildArrayOfNumbers(state.range(0));
    formats::json::parser::DoubleParser item_parser;
    formats::json::parser::ArrayParser<double, formats::json::parser::DoubleParser> parser{item_parser};

    for ([[maybe_unused]] auto _ : state) {
        auto res = formats::json::parser::impl::ParseSingle(parser, input);
        benchmark::DoNotOptimize(res);
    }
}

void JsonParseNumbersSax(benchmark::State& state) { JsonParseNumbersSaxWith(state, ParsingBackend::kRapidJson); }
BENCHMARK(JsonParseNumbersSax)->RangeMultiplier(4)->Range(1, 1024);

void JsonParseNumbersSimdjsonSax(benchmark::State& state) { JsonParseNumbersSaxWith(state, ParsingBackend::kSimdjson); }
BENCHMARK(JsonParseNumbersSimdjsonSax)->RangeMultiplier(4)->Range(1, 1024);

}  // namespace

USERVER_NAMESPACE_END
