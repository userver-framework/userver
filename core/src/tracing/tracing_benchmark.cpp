#include <cstdint>
#include <string>
#include <vector>

#include <benchmark/benchmark.h>
#include <fmt/format.h>

#include <userver/engine/run_standalone.hpp>
#include <userver/logging/impl/logger_base.hpp>
#include <userver/logging/null_logger.hpp>
#include <userver/tracing/span.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

void TracingNoopCtr(benchmark::State& state) {
    engine::RunStandalone([&] {
        for ([[maybe_unused]] auto _ : state) {
            tracing::Span tmp = tracing::Span::MakeRootSpan("name");
            tmp.SetLogLevel(logging::Level::kNone);
            benchmark::DoNotOptimize(tmp.GetSpanId());
        }
    });
}
BENCHMARK(TracingNoopCtr);

void TracingHappyLog(benchmark::State& state) {
    const logging::DefaultLoggerGuard guard{logging::impl::MakeNoopLoggerForTests()};

    engine::RunStandalone([&] {
        for ([[maybe_unused]] auto _ : state) {
            const auto tmp = tracing::Span::MakeRootSpan("name");
            benchmark::DoNotOptimize(tmp.GetSpanId());
        }
    });
}
BENCHMARK(TracingHappyLog);

tracing::Span GetSpanWithOpentracingHttpTags() {
    auto span = tracing::Span::MakeRootSpan("name");
    span.AddTag("meta_code", 200);
    span.AddTag("error", false);
    span.AddTag("http.url", "http://example.com/example");
    return span;
}

void TracingOpentracingCtr(benchmark::State& state) {
    auto logger = logging::MakeNullLogger();
    engine::RunStandalone([&] {
        for ([[maybe_unused]] auto _ : state) {
            const tracing::Span tmp = GetSpanWithOpentracingHttpTags();
            benchmark::DoNotOptimize(tmp.GetSpanId());
        }
    });
}
BENCHMARK(TracingOpentracingCtr);

void TracingScopeTimeLaps(benchmark::State& state) {
    const logging::DefaultLoggerGuard guard{logging::impl::MakeNoopLoggerForTests()};
    std::vector<std::string> scope_names;
    const auto count = state.range(0);
    scope_names.reserve(count);
    for (std::int64_t i = 0; i < count; ++i) {
        scope_names.push_back(fmt::format("attempt.{}.call", i));
    }

    engine::RunStandalone([&] {
        for ([[maybe_unused]] auto _ : state) {
            auto span = tracing::Span::MakeRootSpan("name");
            for (const auto& scope_name : scope_names) {
                const auto scope_time = span.CreateScopeTime(scope_name);
            }
            benchmark::DoNotOptimize(span.GetSpanId());
        }
    });
}
BENCHMARK(TracingScopeTimeLaps)->Arg(1)->Arg(3)->Arg(6)->Arg(12);

}  // namespace

USERVER_NAMESPACE_END
