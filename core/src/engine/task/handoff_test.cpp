#include <userver/engine/impl/handoff_scope.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <future>
#include <limits>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#include <engine/impl/standalone.hpp>
#include <engine/impl/task_context_accessor.hpp>
#include <engine/task/task_context.hpp>
#include <engine/task/task_processor.hpp>
#include <engine/task/task_processor_config.hpp>
#include <engine/task/thread_id_test.hpp>
#include <userver/engine/async.hpp>
#include <userver/engine/deadline.hpp>
#include <userver/engine/future_status.hpp>
#include <userver/engine/impl/awaiter.hpp>
#include <userver/engine/impl/context_accessor.hpp>
#include <userver/engine/run_standalone.hpp>
#include <userver/engine/single_use_event.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/engine/task/cancel.hpp>
#include <userver/engine/task/current_task.hpp>
#include <userver/engine/task/task.hpp>
#include <userver/engine/task/task_with_result.hpp>
#include <userver/utest/utest.hpp>
#include <userver/utils/async.hpp>
#include <userver/utils/function_ref.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

void RunOnSingleWorker(engine::TaskQueueType queue, std::uint32_t handoff_limit, utils::function_ref<void()> test) {
    engine::TaskProcessorConfig config;
    config.worker_threads = 1;
    config.task_processor_queue = queue;
    config.handoff_max_streak = handoff_limit;
    engine::TaskProcessor processor{config, engine::impl::MakeTaskProcessorPools({})};
    engine::impl::RunOnTaskProcessorSync(processor, test);
}

class NotifyOnAppend final : public engine::impl::WeakAwaitable {
public:
    bool IsReady() const noexcept override { return false; }

    void TryAppendAwaiter(engine::impl::AwaiterPtr& awaiter, std::uintptr_t context) override {
        engine::impl::NotifyAndDispose(std::move(awaiter), context);
    }

    engine::impl::AwaiterPtr RemoveAwaiter(engine::impl::Awaiter&, std::uintptr_t) noexcept override { return nullptr; }
};

// The cancellation request predates Sleep's new epoch. Unblock it after Sleep's initial cancellation check
// so FinishSuspending has to recover it from the cancellation reason.
class UnblockCancellationOnAppend final : public engine::impl::WeakAwaitable {
public:
    bool IsReady() const noexcept override { return false; }

    void TryAppendAwaiter(engine::impl::AwaiterPtr& awaiter, std::uintptr_t) override {
        awaiter_ = std::move(awaiter);
        blocker_.reset();
    }

    engine::impl::AwaiterPtr RemoveAwaiter(engine::impl::Awaiter&, std::uintptr_t) noexcept override {
        return std::move(awaiter_);
    }

private:
    std::optional<engine::TaskCancellationBlocker> blocker_{std::in_place};
    engine::impl::AwaiterPtr awaiter_;
};

}  // namespace

class CompletionHandoffTest : public ::testing::TestWithParam<engine::TaskQueueType> {};

INSTANTIATE_TEST_SUITE_P(
    TaskQueues,
    CompletionHandoffTest,
    ::testing::Values(
        engine::TaskQueueType::kGlobalTaskQueue,
        engine::TaskQueueType::kWorkStealingTaskQueue,
        engine::TaskQueueType::kPullPinTaskQueue,
        engine::TaskQueueType::kTSanTaskQueue
    )
);

TEST(CompletionHandoffOrder, CompletionHandoffRespectsStreakLimit) {
    for (const std::uint32_t limit : {0u, 1u, 3u}) {
        // The global queue is FIFO for tasks scheduled by the same worker.
        RunOnSingleWorker(engine::TaskQueueType::kGlobalTaskQueue, limit, [limit] {
            const auto depth_count = 2 * (limit + 1);
            std::vector<engine::TaskWithResult<void>> queued_tasks(depth_count);
            const auto run_chain = [&queued_tasks, limit](const auto& self, std::uint32_t depth) -> void {
                if (depth == 0) {
                    return;
                }
                auto& queued = queued_tasks[depth - 1];
                auto child = engine::AsyncNoTracing([&self, depth, &queued] {
                    self(self, depth - 1);
                    queued = engine::AsyncNoTracing([] {});
                });
                child.Get();
                // The child queued a task before waking this waiter. It runs first whenever the streak is exhausted.
                EXPECT_EQ(queued.IsFinished(), depth % (limit + 1) == 0) << "depth=" << depth << ", limit=" << limit;
            };
            run_chain(run_chain, depth_count);
            for (auto& queued : queued_tasks) {
                queued.Get();
            }
        });
    }
}

TEST_P(CompletionHandoffTest, ZeroLimitMakesScopedTaskAvailableToAnotherWorker) {
    engine::TaskProcessorConfig config;
    config.worker_threads = 2;
    config.task_processor_queue = GetParam();
    config.handoff_max_streak = 0;
    engine::TaskProcessor processor{config, engine::impl::MakeTaskProcessorPools({})};
    engine::impl::RunOnTaskProcessorSync(processor, [] {
        std::promise<void> started;
        const engine::impl::HandoffScope scope;
        auto child = engine::AsyncNoTracing([&started] { started.set_value(); });
        // Keep this worker occupied so only the other worker can start the child.
        EXPECT_EQ(started.get_future().wait_for(utest::kMaxTestWaitTime), std::future_status::ready);
        child.Get();
    });
}

TEST(CompletionHandoffOrder, DisablingScopePreservesCompletionHandoff) {
    engine::TaskProcessorConfig config;
    config.worker_threads = 1;
    config.task_processor_queue = engine::TaskQueueType::kGlobalTaskQueue;
    config.enable_handoff_scope = false;
    engine::TaskProcessor processor{config, engine::impl::MakeTaskProcessorPools({})};
    engine::impl::RunOnTaskProcessorSync(processor, [] {
        auto predecessor = engine::AsyncNoTracing([] {});
        engine::TaskWithResult<void> observer;
        engine::TaskWithResult<bool> child;
        {
            const engine::impl::HandoffScope scope;
            child = engine::AsyncNoTracing([&] {
                observer = engine::AsyncNoTracing([] {});
                return predecessor.IsFinished();
            });
        }
        EXPECT_TRUE(child.Get()) << "The scoped child should queue behind its predecessor";
        EXPECT_FALSE(observer.IsFinished()) << "The child's completion should hand off to its waiter";
        observer.Get();
        predecessor.Get();
    });
}

TEST(CompletionHandoffOrder, ExhaustedStreakQueuesScopedTaskImmediately) {
    RunOnSingleWorker(engine::TaskQueueType::kGlobalTaskQueue, 1, [] {
        const engine::impl::HandoffScope scope;
        auto child = engine::AsyncNoTracing([] {
            engine::TaskWithResult<void> scoped;
            {
                const engine::impl::HandoffScope child_scope;
                scoped = engine::AsyncNoTracing([] {});
            }
            auto observer = engine::AsyncNoTracing([&scoped] { return scoped.IsFinished(); });
            EXPECT_TRUE(observer.Get());
            scoped.Get();
        });
        child.Get();
    });
}

TEST_P(CompletionHandoffTest, QueueDequeueResetsHandoffStreak) {
    RunOnSingleWorker(GetParam(), 1, [] {
        std::array<engine::TaskWithResult<void>, 2> queued_tasks;
        for (auto& queued : queued_tasks) {
            auto child = engine::AsyncNoTracing([&queued] { queued = engine::AsyncNoTracing([] {}); });
            child.Get();
            // Each child starts from the queue, so its waiter can again run ahead of the queued task.
            EXPECT_FALSE(queued.IsFinished());
        }
        for (auto& queued : queued_tasks) {
            queued.Get();
        }
    });
}

TEST(CompletionHandoffOrder, EarlyWakeupResumesViaHandoff) {
    RunOnSingleWorker(engine::TaskQueueType::kGlobalTaskQueue, 1, [] {
        const auto queued = engine::AsyncNoTracing([] {});
        NotifyOnAppend awaitable;
        auto& context = engine::current_task::GetCurrentTaskContext();
        const auto source = context.Sleep(awaitable, engine::Deadline{});
        EXPECT_EQ(source, engine::impl::TaskContext::WakeupSource::kNotify);
        EXPECT_FALSE(queued.IsFinished());
    });
}

TEST(CompletionHandoffOrder, RecoveredCancellationResumesViaHandoff) {
    RunOnSingleWorker(engine::TaskQueueType::kGlobalTaskQueue, 1, [] {
        const auto queued = engine::AsyncNoTracing([] {});
        auto& context = engine::current_task::GetCurrentTaskContext();
        UnblockCancellationOnAppend awaitable;
        context.RequestCancel(engine::TaskCancellationReason::kUserRequest);
        const auto source = context.Sleep(awaitable, engine::Deadline::FromDuration(utest::kMaxTestWaitTime));
        EXPECT_TRUE(context.IsCancellable());
        EXPECT_EQ(source, engine::impl::TaskContext::WakeupSource::kCancelRequest);
        EXPECT_FALSE(queued.IsFinished());
    });
}

TEST(CompletionHandoffOrder, CompletionPermissionExpiresBeforeNextTask) {
    for (const std::uint32_t limit : {0u, 1u}) {
        RunOnSingleWorker(engine::TaskQueueType::kGlobalTaskQueue, limit, [limit] {
            auto first = engine::AsyncNoTracing([] {});
            first.Get();

            // The next spawn should enter the FIFO queue before Yield queues this task.
            auto second = engine::AsyncNoTracing([] {});
            engine::Yield();
            EXPECT_TRUE(second.IsFinished()) << "limit=" << limit;
            second.Get();
        });
    }
}

TEST_P(CompletionHandoffTest, NewHandoffDisplacesPreviousTask) {
    engine::TaskProcessorPoolsConfig pools{};
    pools.queue_type = GetParam();
    engine::RunStandalone(1, pools, [] {
        std::vector<int> execution_order;
        const auto start = [&execution_order](int id) {
            return engine::AsyncNoTracing([&execution_order, id] { execution_order.push_back(id); });
        };

        engine::TaskWithResult<void> first;
        engine::TaskWithResult<void> second;
        {
            const engine::impl::HandoffScope outer_scope;
            {
                const engine::impl::HandoffScope inner_scope;
                first = start(1);
            }
            second = start(2);
        }
        auto queued = engine::AsyncNoTracing([] {});
        EXPECT_EQ(queued.GetState(), engine::Task::State::kQueued);
        EXPECT_EQ(first.GetState(), engine::Task::State::kQueued);
        EXPECT_EQ(second.GetState(), engine::Task::State::kQueued);
        const auto& first_context = engine::impl::TaskContextAccessor::GetContextRef(first);
        const auto& second_context = engine::impl::TaskContextAccessor::GetContextRef(second);
        EXPECT_EQ(first_context.GetThreadPinning(), engine::impl::TaskContext::kUnsetThreadIndex);
        EXPECT_EQ(second_context.GetThreadPinning(), engine::impl::TaskContext::kUnsetThreadIndex);
        const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
        EXPECT_EQ(first.WaitNothrowUntil(deadline), engine::FutureStatus::kReady);
        EXPECT_EQ(second.WaitNothrowUntil(deadline), engine::FutureStatus::kReady);
        queued.Get();
        EXPECT_EQ(execution_order, (std::vector<int>{2, 1}));
        const auto worker_pin = engine::current_task::GetCurrentTaskContext().GetThreadPinning();
        EXPECT_EQ(first_context.GetThreadPinning(), worker_pin);
        EXPECT_EQ(second_context.GetThreadPinning(), worker_pin);
    });
}

TEST_P(CompletionHandoffTest, WokenTaskIsMarkedQueuedWhilePendingHandoff) {
    engine::TaskProcessorPoolsConfig pools{};
    pools.queue_type = GetParam();
    engine::RunStandalone(1, pools, [] {
        engine::SingleUseEvent started;
        engine::SingleUseEvent resume;
        auto task = engine::AsyncNoTracing([&] {
            started.Send();
            resume.WaitNonCancellable();
        });
        started.WaitNonCancellable();
        EXPECT_EQ(task.GetState(), engine::Task::State::kSuspended);
        {
            const engine::impl::HandoffScope scope;
            resume.Send();
        }
        EXPECT_EQ(task.GetState(), engine::Task::State::kQueued);
        task.Get();
    });
}

TEST(HandoffScopeTest, CanBeUsedOutsideCoroutine) {
    ASSERT_FALSE(engine::current_task::IsTaskProcessorThread());
    const engine::impl::HandoffScope scope;
}

TEST(CompletionHandoffOrder, HandoffScopeFollowsTaskAcrossWaits) {
    RunOnSingleWorker(engine::TaskQueueType::kGlobalTaskQueue, std::numeric_limits<std::uint32_t>::max(), [] {
        const auto second_runs_first = [] {
            auto first = engine::AsyncNoTracing([] {});
            auto second = engine::AsyncNoTracing([&first] { return !first.IsFinished(); });
            first.Wait();
            return second.Get();
        };

        {
            const engine::impl::HandoffScope scope;
            auto other = engine::AsyncNoTracing(second_runs_first);
            EXPECT_FALSE(other.Get());
            EXPECT_TRUE(second_runs_first());
        }
        EXPECT_FALSE(second_runs_first());
    });
}

TEST_P(CompletionHandoffTest, YieldKeepsPendingHandoff) {
    engine::TaskProcessorPoolsConfig config{};
    config.queue_type = GetParam();
    engine::RunStandalone(1, config, [] {
        bool child_ran = false;
        const engine::impl::HandoffScope scope;
        auto child = engine::AsyncNoTracing([&child_ran] { child_ran = true; });
        engine::Yield();
        EXPECT_TRUE(child_ran);
        child.Get();
    });
}

TEST(CompletionHandoffOrder, SharedTaskCompletionHandsOffToOneWaiter) {
    RunOnSingleWorker(engine::TaskQueueType::kGlobalTaskQueue, 3, [] {
        engine::SingleUseEvent complete;
        int resumed = 0;
        engine::TaskWithResult<int> resumed_before_dequeue;
        const auto shared = utils::SharedAsync("shared-task", [&complete, &resumed, &resumed_before_dequeue] {
            complete.WaitNonCancellable();
            resumed_before_dequeue = engine::AsyncNoTracing([&resumed] { return resumed; });
        });
        engine::SingleUseEvent first_started;
        auto first = engine::AsyncNoTracing([&first_started, &shared, &resumed] {
            first_started.Send();
            shared.Get();
            ++resumed;
        });
        first_started.WaitNonCancellable();

        // With one worker, this task registers as the second waiter before the producer resumes.
        complete.Send();
        shared.Get();
        ++resumed;
        first.Get();
        EXPECT_EQ(resumed_before_dequeue.Get(), 1);
    });
}

TEST_P(CompletionHandoffTest, SharedTaskCompletionWakesAwaitersOnTheirProcessor) {
    engine::TaskProcessorPoolsConfig config{};
    config.queue_type = GetParam();
    const auto pools = engine::impl::MakeTaskProcessorPools(config);
    auto producer = engine::impl::TaskProcessorHolder::Make(1, "producer", config.queue_type, pools);
    auto consumer = engine::impl::TaskProcessorHolder::Make(1, "consumer", config.queue_type, pools);

    engine::impl::RunOnTaskProcessorSync(*consumer, [&] {
        const auto consumer_thread = test::GetThreadIdSafe();
        engine::SingleUseEvent complete;
        const auto shared_task = utils::SharedAsync(*producer, "shared-task", [&] { complete.WaitNonCancellable(); });
        const auto await_completion = [&] {
            const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
            EXPECT_EQ(shared_task.WaitNothrowUntil(deadline), engine::FutureStatus::kReady);
            EXPECT_TRUE(shared_task.IsFinished());
            EXPECT_EQ(test::GetThreadIdSafe(), consumer_thread);
        };

        engine::SingleUseEvent second_started;
        auto second_awaiter = engine::AsyncNoTracing([&] {
            second_started.Send();
            await_completion();
        });
        second_started.WaitNonCancellable();
        // The consumer has one worker. Both awaiters suspend before this task runs.
        auto release = engine::AsyncNoTracing([&] { complete.Send(); });
        await_completion();
        second_awaiter.Get();
        release.Get();
    });
}

TEST(TaskProcessor, PullPinCompletionResumesOnOriginalWorker) {
    engine::TaskProcessorPoolsConfig config{};
    config.queue_type = engine::TaskQueueType::kPullPinTaskQueue;
    engine::RunStandalone(2, config, [] {
        const auto original_worker = test::GetThreadIdSafe();
        std::promise<void> started;
        std::promise<void> release;
        auto child = engine::AsyncNoTracing([&] {
            EXPECT_NE(test::GetThreadIdSafe(), original_worker);
            started.set_value();
            EXPECT_EQ(release.get_future().wait_for(utest::kMaxTestWaitTime), std::future_status::ready);
        });
        // Keep this worker occupied until the other worker takes the child.
        ASSERT_EQ(started.get_future().wait_for(utest::kMaxTestWaitTime), std::future_status::ready);
        // The child occupies its worker, so this task runs only after Get suspends the parent.
        auto signal = engine::AsyncNoTracing([&] { release.set_value(); });
        child.Get();
        EXPECT_EQ(test::GetThreadIdSafe(), original_worker);
        signal.Get();
    });
}

TEST_P(CompletionHandoffTest, DirectHandoffReusesQueueOverloadDecision) {
    engine::TaskProcessorPoolsConfig pools{};
    pools.queue_type = GetParam();
    engine::RunStandalone(1, pools, [] {
        auto& processor = engine::current_task::GetTaskProcessor();
        engine::TaskProcessorSettings settings;
        settings.wait_queue_overload.action = engine::TaskProcessorSettingsOverloadAction::kIgnore;
        settings.wait_queue_overload.time_limit_us = std::chrono::hours{1};
        settings.wait_queue_overload.sensor_time_limit_us = std::chrono::hours{1};
        processor.SetSettings(settings, {});
        const auto& counter = processor.GetTaskCounter();
        const auto overloaded = counter.GetTasksOverload().value;
        const auto slow = counter.GetTasksOverloadSensor().value;
        const auto fast = counter.GetTasksNoOverloadSensor().value;

        // The single worker dequeues the child and then resumes the parent directly.
        auto child = engine::AsyncNoTracing([] {});
        const auto now = std::chrono::steady_clock::now();
        engine::impl::TaskContextAccessor::GetContextRef(child).SetQueueWaitTimepoint(now - std::chrono::hours{2});
        engine::current_task::GetCurrentTaskContext().SetQueueWaitTimepoint(now);
        child.Get();

        EXPECT_EQ(counter.GetTasksOverload().value, overloaded + 2);
        EXPECT_EQ(counter.GetTasksOverloadSensor().value, slow + 1);
        EXPECT_EQ(counter.GetTasksNoOverloadSensor().value, fast);
    });
}

USERVER_NAMESPACE_END
