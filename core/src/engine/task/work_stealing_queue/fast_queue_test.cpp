#include <array>
#include <atomic>
#include <cstddef>
#include <vector>

#include <compiler/relax_cpu.hpp>
#include <engine/task/task_context.hpp>
#include <engine/task/task_processor_config.hpp>
#include <engine/task/work_stealing_queue/coordinator.hpp>
#include <engine/task/work_stealing_queue/local_queue.hpp>
#include <engine/task/work_stealing_queue/queue.hpp>
#include <engine/task/work_stealing_queue/worker.hpp>
#include <userver/engine/async.hpp>
#include <userver/engine/get_all.hpp>
#include <userver/engine/run_standalone.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/engine/task/current_task.hpp>
#include <userver/engine/task/task_processor_fwd.hpp>
#include <userver/utest/utest.hpp>

USERVER_NAMESPACE_BEGIN

TEST(FastWorkStealingQueue, Smoke) {
    engine::TaskProcessorPoolsConfig config{};
    config.queue_type = engine::TaskQueueType::kWorkStealingTaskQueue;

    static constexpr std::size_t kWorkerThreads = 4;
    engine::RunStandalone(kWorkerThreads, config, []() {
        std::atomic<std::size_t> counter{0};

        constexpr std::size_t kTasks = kWorkerThreads * 100;
        std::vector<engine::TaskWithResult<void>> tasks;
        tasks.reserve(kTasks);
        for (std::size_t i = 0; i < kTasks; ++i) {
            tasks.emplace_back(engine::AsyncNoTracing([&counter] { counter.fetch_add(1); }));
        }

        engine::GetAll(tasks);
        EXPECT_EQ(counter.load(), kTasks);
    });
}

TEST(FastWorkStealingQueue, QueueSizeIncludesTasksOffloadedToGlobalQueue) {
    engine::TaskProcessorPoolsConfig config{};
    config.queue_type = engine::TaskQueueType::kWorkStealingTaskQueue;

    engine::RunStandalone(1, config, [] {
        const auto& processor = engine::current_task::GetTaskProcessor();
        constexpr std::size_t kTasks = engine::fast::kLocalQueueCapacity + 1;
        std::vector<engine::TaskWithResult<void>> tasks;
        tasks.reserve(kTasks);
        for (std::size_t i = 0; i < kTasks; ++i) {
            tasks.emplace_back(engine::AsyncNoTracing([] {}));
        }
        EXPECT_EQ(engine::GetQueueSize(processor), kTasks);

        engine::GetAll(tasks);
        EXPECT_EQ(engine::GetQueueSize(processor), 0);
    });
}

TEST(FastWorkStealingQueue, NestedSpawn) {
    engine::TaskProcessorPoolsConfig config{};
    config.queue_type = engine::TaskQueueType::kWorkStealingTaskQueue;

    engine::RunStandalone(4, config, []() {
        std::atomic<std::size_t> counter{0};

        auto payload = [&counter]() {
            for (std::size_t i = 0; i < 10; ++i) {
                engine::AsyncNoTracing([&counter] { counter.fetch_add(1); }).Wait();
                engine::Yield();
            }
        };

        std::vector<engine::TaskWithResult<void>> tasks;
        static constexpr std::size_t kTaskCount = 4;
        tasks.reserve(kTaskCount);
        for (std::size_t i = 0; i < kTaskCount; ++i) {
            tasks.emplace_back(engine::AsyncNoTracing(payload));
        }
        engine::GetAll(tasks);

        EXPECT_EQ(counter.load(), 40U);
    });
}

namespace {

UTEST_MT(FastWorkStealingQueue, LocalPushDoesNotLoseWakeup, 2) {
    constexpr std::size_t kRounds = 200'000;
    constexpr std::size_t kWorkers = 2;
    engine::TaskProcessorConfig config;
    config.worker_threads = kWorkers;
    engine::fast::Queue owner{config};
    engine::fast::Coordinator coordinator{kWorkers};
    engine::fast::Worker producer{owner, coordinator, 0, kWorkers};
    engine::fast::Worker thief{owner, coordinator, 1, kWorkers};
    auto& task = engine::current_task::GetCurrentTaskContext();

    std::atomic<std::size_t> start{0};
    std::atomic<std::size_t> done{0};
    const auto wait_for_round = [](const std::atomic<std::size_t>& counter, std::size_t round) {
        compiler::RelaxCpu relax;
        while (counter.load(std::memory_order_acquire) != round) {
            relax();
        }
    };

    auto publisher = engine::AsyncNoTracing([&producer, &coordinator, &task, &start, &done, wait_for_round] {
        for (std::size_t round = 1; round <= kRounds; ++round) {
            wait_for_round(start, round);
            producer.Push(&task);
            coordinator.NotifyNewTask();
            done.store(round, std::memory_order_release);
        }
    });

    std::size_t missed_wakeups = 0;
    std::array<engine::impl::TaskContext*, 1> buffer{};
    for (std::size_t round = 1; round <= kRounds; ++round) {
        start.store(round, std::memory_order_release);
        // Match the producer's spin pause so that Push can race with the worker registering as idle.
        compiler::RelaxCpu::YieldCpuDebug();
        coordinator.StepDownAsActiveWorker(thief);
        const auto stolen = producer.StealTasks(buffer);

        // A real worker would now sleep indefinitely if it missed both the task and the wakeup.
        // Wait for NotifyNewTask to finish before checking the idle list instead of actually sleeping.
        wait_for_round(done, round);
        if (stolen == 0) {
            missed_wakeups += thief.is_linked();
            producer.StealTasks(buffer);
        }
        coordinator.BecomeActiveWorker(thief);
    }
    publisher.Get();
    EXPECT_EQ(missed_wakeups, 0);
}

}  // namespace

USERVER_NAMESPACE_END
