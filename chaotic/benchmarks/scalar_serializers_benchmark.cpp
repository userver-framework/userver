#include <chrono>
#include <cstddef>

#include <benchmark/benchmark.h>

#include <userver/chaotic/io/std/chrono/milliseconds.hpp>
#include <userver/formats/json/serialize.hpp>
#include <userver/formats/json/value.hpp>
#include <userver/formats/serialize/to.hpp>

#include <schemas/scalar_serializers.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

constexpr std::size_t kIntegerFieldCount = 128;

enum class ExtrasShape { kAbsentOptionals, kOptionalScalars, kCustomConversion };

void ChaoticIntegerFields128(benchmark::State& state) {
    const ns::BuiltinIntegerFields128 value;
    for (auto _ : state) {
        benchmark::DoNotOptimize(Serialize(value, formats::serialize::To<formats::json::Value>{}));
    }
    state.SetItemsProcessed(state.iterations() * kIntegerFieldCount);
}

ns::ScalarFieldsWithExtras MakeExtrasInput(ExtrasShape shape) {
    ns::ScalarFieldsWithExtras value;
    value.count = 42;
    value.extra = formats::json::FromString(R"({"before":1,"count":"old","optional":2,"after":3})");
    if (shape != ExtrasShape::kAbsentOptionals) {
        value.optional = 43;
        value.nullable = 44;
        value.label = "label";
    }
    if (shape == ExtrasShape::kCustomConversion) {
        value.custom = std::chrono::milliseconds{45};
    }
    return value;
}

template <ExtrasShape kShape>
void ChaoticScalarExtras(benchmark::State& state) {
    const auto value = MakeExtrasInput(kShape);
    for (auto _ : state) {
        benchmark::DoNotOptimize(Serialize(value, formats::serialize::To<formats::json::Value>{}));
    }
    state.SetItemsProcessed(state.iterations());
}

BENCHMARK(ChaoticIntegerFields128);
BENCHMARK_TEMPLATE(ChaoticScalarExtras, ExtrasShape::kAbsentOptionals);
BENCHMARK_TEMPLATE(ChaoticScalarExtras, ExtrasShape::kOptionalScalars);
BENCHMARK_TEMPLATE(ChaoticScalarExtras, ExtrasShape::kCustomConversion);

}  // namespace

USERVER_NAMESPACE_END
