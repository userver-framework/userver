#include <array>
#include <atomic>
#include <cstddef>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include <compiler/relax_cpu.hpp>
#include <engine/impl/task_context_accessor.hpp>
#include <engine/task/task_context.hpp>
#include <engine/task/task_processor_config.hpp>
#include <engine/task/work_stealing_queue/coordinator.hpp>
#include <engine/task/work_stealing_queue/local_queue.hpp>
#include <engine/task/work_stealing_queue/queue.hpp>
#include <engine/task/work_stealing_queue/worker.hpp>
#include <userver/engine/async.hpp>
#include <userver/engine/deadline.hpp>
#include <userver/engine/get_all.hpp>
#include <userver/engine/impl/task_context_factory.hpp>
#include <userver/engine/run_standalone.hpp>
#include <userver/engine/single_use_event.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/engine/task/current_task.hpp>
#include <userver/engine/task/task.hpp>
#include <userver/engine/task/task_processor_fwd.hpp>
#include <userver/utest/utest.hpp>
#include <userver/utils/fast_scope_guard.hpp>

USERVER_NAMESPACE_BEGIN

namespace engine::fast {

class ExternalPushTest : public ::testing::Test {
protected:
    Queue& GetQueue() { return queue_; }

    std::unique_lock<std::mutex> BlockWakeup() {
        queue_.coordinator_.StepDownAsActiveWorker(queue_.workers_[0]);
        return std::unique_lock{queue_.coordinator_.mutex_};
    }

    bool WaitAndReleaseTask() {
        const auto deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);
        compiler::RelaxCpu relax;
        while (!queue_.global_queue_.TryPop()) {
            if (deadline.IsReached()) {
                return false;
            }
            relax();
        }
        return true;
    }

    void TearDown() override {
        queue_.StopProcessing();
        // The producer may have published the task after the deadline.
        queue_.global_queue_.TryPop();
    }

private:
    Queue queue_{TaskProcessorConfig{.worker_threads = 2}};
};

UTEST_F(ExternalPushTest, KeepsTaskAliveThroughNotification) {
    auto token = std::make_shared<int>();
    const std::weak_ptr<int> payload{token};

    // A wakeup before Start() can enqueue a task without a local reference reserve.
    auto pending = impl::MakeTask({}, [token = std::move(token)] { return *token; }).Extract();

    // Pause the producer between publishing the task and waking a worker.
    auto lock = BlockWakeup();
    std::thread producer{[this, &pending] { GetQueue().Push(std::move(pending)); }};
    EXPECT_TRUE(WaitAndReleaseTask());
    EXPECT_FALSE(payload.expired());

    lock.unlock();
    producer.join();
    EXPECT_TRUE(payload.expired());
}

UTEST_F(ExternalPushTest, KeepsResultAliveAfterTaskFinishes) {
    auto token = std::make_shared<int>();
    const std::weak_ptr<int> payload{token};
    SingleUseEvent started;
    SingleUseEvent resume;
    auto task = AsyncNoTracing([token = std::move(token), &started, &resume]() mutable {
        started.Send();
        resume.Wait();
        return std::move(token);
    });

    // On a single worker the task has suspended by the time we get control back.
    started.Wait();
    ASSERT_EQ(task.GetState(), Task::State::kSuspended);
    auto pending = impl::TaskContextAccessor::GetContext(task);
    {
        auto lock = BlockWakeup();
        std::thread producer{[this, &pending] { GetQueue().Push(std::move(pending)); }};
        const utils::FastScopeGuard cleanup{[&lock, &producer]() noexcept {
            lock.unlock();
            producer.join();
        }};
        ASSERT_TRUE(WaitAndReleaseTask());

        // The fixture queue models the external push. Resume the task on its actual TaskProcessor
        // and drop the last handle without extracting the result from the context.
        resume.Send();
        task.Wait();
        impl::TaskContextAccessor::ExtractContext(std::move(task)).reset();
        EXPECT_FALSE(payload.expired());
    }
    EXPECT_TRUE(payload.expired());
}

}  // namespace engine::fast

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
