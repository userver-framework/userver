#include <benchmark/benchmark.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <userver/engine/async.hpp>
#include <userver/engine/impl/awaiter.hpp>
#include <userver/engine/run_standalone.hpp>
#include <userver/utils/assert.hpp>

#include <engine/impl/wait_list.hpp>

USERVER_NAMESPACE_BEGIN

using engine::impl::AwaiterPtr;
using engine::impl::WaitList;

namespace {

constexpr std::size_t kAwaiterCount = 1024 * 64;
constexpr std::size_t kIterationsCount = 1024 * 16;

constexpr std::uintptr_t kUnusedContext = 0;

class BenchmarkAwaiter final : public engine::impl::PolymorphicAwaiter {
public:
    void NotifyAndDispose(std::uintptr_t) noexcept override {
        UINVARIANT(false, "WaitList benchmark only appends and removes awaiters");
    }

    // The benchmark owns the awaiter across successive append/remove pairs.
    void DisposeWithoutNotification() noexcept override {}
};

}  // namespace

static void WaitListInsertion(benchmark::State& state) {
    engine::RunStandalone([&] {
        std::size_t i = 0;
        WaitList wl;

        std::vector<BenchmarkAwaiter> awaiters(kAwaiterCount);
        {
            WaitList::Lock guard{wl};
            for ([[maybe_unused]] auto _ : state) {
                wl.Append(guard, AwaiterPtr{&awaiters[i]}, kUnusedContext);

                if (++i == kAwaiterCount) {
                    state.PauseTiming();
                    while (i != 0) {
                        wl.Remove(guard, awaiters[--i], kUnusedContext);
                    }
                    state.ResumeTiming();
                }
            }
        }

        WaitList::Lock guard{wl};
        while (i != 0) {
            wl.Remove(guard, awaiters[--i], kUnusedContext);
        }
    });
}
BENCHMARK(WaitListInsertion)->Iterations(kIterationsCount);

static void WaitListRemoval(benchmark::State& state) {
    engine::RunStandalone([&] {
        WaitList wl;

        std::vector<BenchmarkAwaiter> awaiters(kAwaiterCount);

        WaitList::Lock guard{wl};
        for (auto& awaiter : awaiters) {
            wl.Append(guard, AwaiterPtr{&awaiter}, kUnusedContext);
        }

        std::size_t i = 0;
        for ([[maybe_unused]] auto _ : state) {
            wl.Remove(guard, awaiters[i], kUnusedContext);

            if (++i == kAwaiterCount) {
                state.PauseTiming();
                i = 0;
                {
                    for (auto& awaiter : awaiters) {
                        wl.Append(guard, AwaiterPtr{&awaiter}, kUnusedContext);
                    }
                }
                state.ResumeTiming();
            }
        }

        while (i != kAwaiterCount) {
            wl.Remove(guard, awaiters[i], kUnusedContext);
            ++i;
        }
    });
}
BENCHMARK(WaitListRemoval)->Iterations(kIterationsCount);

static void WaitListAddRemoveContention(benchmark::State& state) {
    engine::RunStandalone(state.range(0), [&] {
        std::atomic<bool> run{true};
        WaitList wl;

        std::vector<engine::TaskWithResult<void>> tasks;
        tasks.reserve(state.range(0) - 1);
        for (int i = 0; i < state.range(0) - 1; i++) {
            tasks.push_back(engine::AsyncNoTracing([&]() {
                BenchmarkAwaiter awaiter;
                while (run) {
                    {
                        WaitList::Lock guard{wl};
                        wl.Append(guard, AwaiterPtr{&awaiter}, kUnusedContext);
                    }
                    WaitList::Lock guard{wl};
                    wl.Remove(guard, awaiter, kUnusedContext);
                }
            }));
        }

        BenchmarkAwaiter awaiter;
        for ([[maybe_unused]] auto _ : state) {
            {
                WaitList::Lock guard{wl};
                wl.Append(guard, AwaiterPtr{&awaiter}, kUnusedContext);
            }
            WaitList::Lock guard{wl};
            wl.Remove(guard, awaiter, kUnusedContext);
        }

        run = false;
    });
}
BENCHMARK(WaitListAddRemoveContention)->RangeMultiplier(2)->Range(1, 2)->UseRealTime();

static void WaitListAddRemoveContentionUnbalanced(benchmark::State& state) {
    engine::RunStandalone(state.range(0), [&] {
        std::atomic<bool> run{true};
        WaitList wl;

        std::vector<engine::TaskWithResult<void>> tasks;
        tasks.reserve(state.range(0) - 1);
        for (int i = 0; i < state.range(0) - 1; i++) {
            tasks.push_back(engine::AsyncNoTracing([&]() {
                std::vector<BenchmarkAwaiter> awaiters(kAwaiterCount);
                while (run) {
                    for (auto& awaiter : awaiters) {
                        WaitList::Lock guard{wl};
                        wl.Append(guard, AwaiterPtr{&awaiter}, kUnusedContext);
                    }
                    for (auto& awaiter : awaiters) {
                        WaitList::Lock guard{wl};
                        wl.Remove(guard, awaiter, kUnusedContext);
                    }
                }
            }));
        }

        std::vector<BenchmarkAwaiter> awaiters(kAwaiterCount);
        for ([[maybe_unused]] auto _ : state) {
            for (auto& awaiter : awaiters) {
                WaitList::Lock guard{wl};
                wl.Append(guard, AwaiterPtr{&awaiter}, kUnusedContext);
            }
            for (auto& awaiter : awaiters) {
                WaitList::Lock guard{wl};
                wl.Remove(guard, awaiter, kUnusedContext);
            }
        }

        run = false;
    });
}

// This benchmark has been restricted to using only 1 thread, because a single
// iteration of it (the multithreaded version) could easily take about 10
// minutes on a modern CPU.
//
// That happened because each thread of the benchmark locks and unlocks the same
// std::mutex in a rapid succession. Most of the times, the thread, which
// previously owned the mutex, just re-locks it again without giving the other
// threads an opportunity to work on the WaitList. On top of it, for a benchmark
// iteration to complete, the rare ownership switch is required to have occurred
// A LOT of times (once per awaiter).
BENCHMARK(WaitListAddRemoveContentionUnbalanced)
    ->RangeMultiplier(2)
    ->Range(1, 1)
    ->Unit(benchmark::kMillisecond)
    ->UseRealTime();

USERVER_NAMESPACE_END
