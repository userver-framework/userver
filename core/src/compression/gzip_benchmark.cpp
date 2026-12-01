#include <benchmark/benchmark.h>

#include <chrono>
#include <random>
#include <string>

#include <userver/compression/gzip.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

std::string GenerateRandomData(std::size_t size) {
    std::mt19937 random_device(std::chrono::steady_clock::now().time_since_epoch().count());
    std::uniform_int_distribution dist(0, 25);

    std::string output;
    for (std::size_t ind = 0; ind < size; ++ind) {
        const char rand_char = 'a' + static_cast<char>(dist(random_device));
        output.push_back(rand_char);
    }

    return output;
}

void GzipDecompress(benchmark::State& state) {
    for ([[maybe_unused]] auto _ : state) {
        state.PauseTiming();
        const auto compressed = compression::gzip::Compress(GenerateRandomData(state.range(0)));
        state.ResumeTiming();

        auto decompressed = compression::gzip::Decompress(compressed, 1 << 30);
        benchmark::DoNotOptimize(decompressed);
    }
}

}  // namespace

BENCHMARK(GzipDecompress)->RangeMultiplier(2)->Range(1 << 10, 1 << 15);

USERVER_NAMESPACE_END
