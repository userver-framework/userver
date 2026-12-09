#include <engine/task/task_processor.hpp>

#include <atomic>
#include <chrono>
#include <thread>
#include <utility>
#include <vector>

#include <engine/impl/task_context_accessor.hpp>
#include <engine/task/task_context.hpp>
#include <engine/task/task_processor_config.hpp>
#include <userver/engine/async.hpp>
#include <userver/engine/future.hpp>
#include <userver/engine/impl/task_context_factory.hpp>
#include <userver/engine/impl/task_context_holder.hpp>
#include <userver/engine/single_consumer_event.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/engine/task/cancel.hpp>
#include <userver/engine/task/current_task.hpp>
#include <userver/engine/task/task_base.hpp>
#include <userver/engine/task/task_with_result.hpp>
#include <userver/utest/utest.hpp>

USERVER_NAMESPACE_BEGIN

UTEST(TaskProcessor, Overload) {
    constexpr std::size_t kCreatedTasksCount = 1100;
    constexpr std::size_t kMinCanceledTasksCount = 100;

    std::vector<engine::TaskWithResult<void>> tasks;
    tasks.reserve(kCreatedTasksCount);

    for (size_t i = 0; i < kCreatedTasksCount; ++i) {
        tasks.push_back(engine::AsyncNoTracing([]() {}));
    }

    // Enable the limit after enqueueing, while the only worker is still running this task.
    engine::TaskProcessorSettings settings{};
    settings.wait_queue_overload.action = engine::TaskProcessorSettingsOverloadAction::kCancel;
    settings.wait_queue_overload.length_limit = 500;
    auto& processor = engine::current_task::GetTaskProcessor();
    processor.SetSettings(settings, {});

    std::size_t canceled_tasks_count{0};
    for (auto& task : tasks) {
        task.Wait();
        if (engine::Task::State::kCancelled == task.GetState()) {
            ++canceled_tasks_count;
        }
    }

    // With one worker, each queued task has a 1/2 chance of triggering the first queue length check.
    // The chance of detecting overload among the first 500 tasks is 1 - (1/2)^500. At that point,
    // at least 1100 - 500 - 500 = 100 more tasks can be cancelled before the queue drops below the limit.
    EXPECT_GE(canceled_tasks_count, kMinCanceledTasksCount);
    EXPECT_EQ(processor.GetTaskCounter().GetCancelledTasksOverload().value, canceled_tasks_count);

    // Once the queue size goes down, new tasks should stop being cancelled.
    for (std::size_t i = 0; i < 10; ++i) {
        auto task = engine::AsyncNoTracing([]() {});
        task.Wait();
        EXPECT_EQ(task.GetState(), engine::Task::State::kCompleted);
    }
}

UTEST_MT(TaskProcessor, ShutdownCancelsAlreadyQueuedTask, 1) {
    auto task = engine::AsyncNoTracing([] {});
    engine::current_task::GetTaskProcessor().InitiateShutdown();

    const engine::TaskCancellationBlocker blocker;
    task.Wait();
    EXPECT_EQ(task.GetState(), engine::Task::State::kCancelled);
    EXPECT_EQ(task.CancellationReason(), engine::TaskCancellationReason::kShutdown);
}

UTEST_MT(TaskProcessor, ShutdownTakesPrecedenceOverQueueWaitTimeout, 1) {
    auto& processor = engine::current_task::GetTaskProcessor();
    engine::TaskProcessorSettings settings{};
    settings.wait_queue_overload.action = engine::TaskProcessorSettingsOverloadAction::kCancel;
    settings.wait_queue_overload.time_limit_us = std::chrono::hours{1};
    processor.SetSettings(settings, {});

    auto task = engine::AsyncNoTracing([] {});
    const auto queued_at = std::chrono::steady_clock::now() - std::chrono::hours{2};
    engine::impl::TaskContextAccessor::GetContextRef(task).SetQueueWaitTimepoint(queued_at);
    const auto& counters = processor.GetTaskCounter();
    const auto overload_count = counters.GetTasksOverload().value;
    const auto cancelled_overload_count = counters.GetCancelledTasksOverload().value;
    processor.InitiateShutdown();

    const engine::TaskCancellationBlocker blocker;
    task.Wait();
    EXPECT_GT(counters.GetTasksOverload().value, overload_count);
    EXPECT_EQ(counters.GetCancelledTasksOverload().value, cancelled_overload_count);
    EXPECT_EQ(task.CancellationReason(), engine::TaskCancellationReason::kShutdown);
}

UTEST_MT(TaskProcessor, MetricsAliveAndRunning, 2) {
    auto& task_counter = engine::current_task::GetTaskProcessor().GetTaskCounter();

    EXPECT_EQ(task_counter.GetRunningTasks(), 1);

    std::atomic<bool> ready{false};
    auto task = engine::AsyncNoTracing([&ready] {
        ready = true;
        // wait until end of test
        while (ready) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });

    // wait until task is running
    while (!ready) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_EQ(task_counter.GetRunningTasks(), 2);

    ready = false;
    task.Get();

    // Task decrements `RunningTasks` metric after setting its `IsFinished`.
    while (task_counter.GetRunningTasks() == 2) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    EXPECT_EQ(task_counter.GetRunningTasks(), 1);
}

UTEST(TaskProcessor, CancellationBeforeBootstrapQueuesOnlyOnce) {
    auto& processor = engine::current_task::GetTaskProcessor();
    const auto queued_before = processor.GetTaskQueueSize();
    auto holder = engine::impl::MakeTask({}, [] { FAIL() << "Cancelled task ran"; });
    auto context = std::move(holder).Extract();
    context->RequestCancel(engine::TaskCancellationReason::kUserRequest);
    auto task = engine::TaskWithResult<void>{engine::impl::TaskContextHolder{std::move(context)}};

    EXPECT_EQ(processor.GetTaskQueueSize(), queued_before + 1);
    UEXPECT_THROW(task.Get(), engine::TaskCancelledException);
}

UTEST(TaskProcessor, CriticalTaskCancelledBeforeBootstrapQueuesOnlyOnce) {
    auto& processor = engine::current_task::GetTaskProcessor();
    const auto queued_before = processor.GetTaskQueueSize();
    auto holder = engine::impl::MakeTask({.importance = engine::Task::Importance::kCritical}, [] {
        EXPECT_TRUE(engine::current_task::ShouldCancel());
        return 42;
    });
    auto context = std::move(holder).Extract();
    context->RequestCancel(engine::TaskCancellationReason::kUserRequest);
    auto task = engine::TaskWithResult<int>{engine::impl::TaskContextHolder{std::move(context)}};

    EXPECT_EQ(processor.GetTaskQueueSize(), queued_before + 1);
    EXPECT_EQ(task.Get(), 42);
}

UTEST(TaskProcessor, CancellationTokensFromCriticalTaskCancelledBeforeBootstrap) {
    // Regression test for TaskContext reference counting when RequestCancel() wakes the task before Start().
    // For example, acquiring a TaskCancellationToken on a 64-bit platform decrements local_references_.
    // The atomic refcount must already include the reference that the token will release.
    for (std::size_t token_count = 0; token_count < 16; ++token_count) {
        SCOPED_TRACE(token_count);
        engine::Promise<std::vector<engine::TaskCancellationToken>> tokens_promise;
        auto tokens_future = tokens_promise.get_future();
        engine::SingleConsumerEvent tokens_destroyed;
        auto holder = engine::impl::MakeTask(
            {.importance = engine::Task::Importance::kCritical},
            [token_count, promise = std::move(tokens_promise), &tokens_destroyed]() mutable {
                std::vector<engine::TaskCancellationToken> tokens;
                tokens.reserve(token_count);
                for (std::size_t i = 0; i < token_count; ++i) {
                    tokens.push_back(engine::current_task::GetCancellationToken());
                }
                promise.set_value(std::move(tokens));
                const engine::TaskCancellationBlocker blocker;
                return tokens_destroyed.WaitForEvent();
            }
        );
        auto context = std::move(holder).Extract();
        context->RequestCancel(engine::TaskCancellationReason::kUserRequest);
        auto child = engine::TaskWithResult<bool>{engine::impl::TaskContextHolder{std::move(context)}};

        auto tokens = tokens_future.get();
        EXPECT_EQ(tokens.size(), token_count);
        tokens.clear();
        tokens_destroyed.Send();
        EXPECT_TRUE(child.Get());
    }
}

USERVER_NAMESPACE_END
