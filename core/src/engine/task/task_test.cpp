#include <userver/utest/utest.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <thread>

#include <userver/engine/async.hpp>
#include <userver/engine/condition_variable.hpp>
#include <userver/engine/deadline.hpp>
#include <userver/engine/exception.hpp>
#include <userver/engine/run_standalone.hpp>
#include <userver/engine/single_consumer_event.hpp>
#include <userver/engine/single_use_event.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/engine/task/cancel.hpp>
#include <userver/engine/task/task.hpp>
#include <userver/utils/task_builder.hpp>
#include <utils/sys_info.hpp>

USERVER_NAMESPACE_BEGIN

using namespace std::chrono_literals;

TEST(Task, Ctr) { const engine::Task task; }

UTEST(Task, Wait) {
    auto task = engine::AsyncNoTracing([] {});
    task.Wait();
    EXPECT_TRUE(task.IsFinished());
    EXPECT_EQ(engine::Task::State::kCompleted, task.GetState());
}

UTEST(Task, BlockingWait) {
    engine::SingleConsumerEvent started;
    engine::SingleConsumerEvent allow_finish;
    engine::SingleConsumerEvent waiter_done;
    auto task = engine::AsyncNoTracing([&started, &allow_finish] {
        started.Send();
        EXPECT_TRUE(allow_finish.WaitForEvent());
    });
    EXPECT_TRUE(started.WaitForEvent());

    std::thread waiter{[&task, &waiter_done] {
        task.BlockingWait();
        waiter_done.Send();
    }};
    // Give the waiter thread a chance to go to sleep. If it does not make it in
    // time, that is fine — there will be no flake.
    engine::SleepFor(10ms);
    allow_finish.Send();
    EXPECT_TRUE(waiter_done.WaitForEvent());
    waiter.join();

    EXPECT_TRUE(task.IsFinished());
    EXPECT_EQ(engine::Task::State::kCompleted, task.GetState());
}

UTEST(Task, ConcurrentBlockingWaitOnSharedTask) {
    const auto deadline = engine::Deadline::FromDuration(200ms);
    do {
        engine::SingleUseEvent allow_finish;
        const auto task = utils::TaskBuilder{}.NoTracing().Background().BuildShared([&allow_finish] {
            allow_finish.WaitNonCancellable();
        });

        std::array<engine::SingleUseEvent, 2> started;
        const auto wait = [&task, &started](std::size_t i) {
            started[i].Send();
            task.BlockingWait();
            EXPECT_TRUE(task.IsFinished());
        };
        std::thread first{wait, 0};
        std::thread second{wait, 1};
        for (auto& event : started) {
            event.WaitNonCancellable();
        }

        allow_finish.Send();
        task.Wait();
        first.join();
        second.join();
    } while (!deadline.IsReached());
}

UTEST(Task, BlockingWaitAlreadyFinished) {
    auto task = engine::AsyncNoTracing([] {});
    task.Wait();

    engine::SingleConsumerEvent waiter_done;
    std::thread waiter{[&task, &waiter_done] {
        task.BlockingWait();
        waiter_done.Send();
    }};
    EXPECT_TRUE(waiter_done.WaitForEvent());
    waiter.join();

    EXPECT_TRUE(task.IsFinished());
    EXPECT_EQ(engine::Task::State::kCompleted, task.GetState());
}

UTEST(Task, Yield) { engine::Yield(); }

UTEST(Task, WaitFor) {
    auto task = engine::AsyncNoTracing([] {});
    task.WaitFor(utest::kMaxTestWaitTime);
    EXPECT_TRUE(task.IsFinished());
    EXPECT_EQ(engine::Task::State::kCompleted, task.GetState());
}

UTEST(Task, EarlyCancel) {
    auto task = engine::AsyncNoTracing([] { ADD_FAILURE() << "Cancelled task has started"; });
    task.RequestCancel();
    task.WaitFor(100ms);
    EXPECT_TRUE(task.IsFinished());
    EXPECT_EQ(engine::Task::State::kCancelled, task.GetState());
}

UTEST(Task, EarlyCancelResourceCleanup) {
    auto shared = std::make_shared<int>(1);
    const std::weak_ptr<int> weak = shared;

    // Unlike `engine::TaskWithResult` the `engine::Task` frees resources on
    // finish
    engine::Task task = engine::AsyncNoTracing([shared = std::move(shared)] {
        ADD_FAILURE() << "Cancelled task has started";
    });

    task.RequestCancel();
    task.WaitFor(100ms);
    EXPECT_FALSE(weak.lock());
    EXPECT_TRUE(task.IsFinished());
    EXPECT_EQ(engine::Task::State::kCancelled, task.GetState());
}

UTEST(Task, EarlyCancelCritical) {
    auto task = engine::CriticalAsyncNoTracing([] { return true; });
    task.RequestCancel();
    task.WaitFor(100ms);
    EXPECT_TRUE(task.IsFinished());
    EXPECT_EQ(engine::Task::State::kCompleted, task.GetState());
    EXPECT_TRUE(task.Get());
}

UTEST(Task, Cancel) {
    auto task = engine::AsyncNoTracing([] {
        engine::InterruptibleSleepFor(utest::kMaxTestWaitTime);
        EXPECT_TRUE(engine::current_task::IsCancelRequested());
    });
    engine::Yield();
    EXPECT_FALSE(task.IsFinished());
    task.RequestCancel();
    task.WaitFor(100ms);
    EXPECT_TRUE(task.IsFinished());
    EXPECT_EQ(engine::Task::State::kCompleted, task.GetState());
}

UTEST(Task, SyncCancel) {
    auto task = engine::AsyncNoTracing([] {
        engine::InterruptibleSleepFor(utest::kMaxTestWaitTime);
        EXPECT_TRUE(engine::current_task::IsCancelRequested());
    });
    engine::Yield();
    EXPECT_FALSE(task.IsFinished());
    EXPECT_TRUE(task.IsValid());

    task.SyncCancel();
    EXPECT_TRUE(task.IsFinished());
    EXPECT_TRUE(task.IsValid());
    EXPECT_EQ(engine::Task::State::kCompleted, task.GetState());

    task.SyncCancel();
    EXPECT_TRUE(task.IsFinished());
    EXPECT_TRUE(task.IsValid());
    EXPECT_EQ(engine::Task::State::kCompleted, task.GetState());
}

UTEST(Task, CancelWithPoint) {
    auto task = engine::AsyncNoTracing([] {
        engine::InterruptibleSleepFor(utest::kMaxTestWaitTime);
        engine::current_task::CancellationPoint();
        ADD_FAILURE() << "Task ran past cancellation point";
    });
    engine::Yield();
    EXPECT_FALSE(task.IsFinished());
    task.RequestCancel();
    task.WaitFor(100ms);
    EXPECT_TRUE(task.IsFinished());
    EXPECT_EQ(engine::Task::State::kCancelled, task.GetState());
}

UTEST(Task, AutoCancel) {
    bool initial_task_was_canceled = false;
    {
        auto task = engine::AsyncNoTracing([&initial_task_was_canceled] {
            engine::InterruptibleSleepFor(utest::kMaxTestWaitTime);
            EXPECT_TRUE(engine::current_task::IsCancelRequested());
            initial_task_was_canceled = engine::current_task::IsCancelRequested();
        });
        engine::Yield();
        EXPECT_FALSE(task.IsFinished());
        EXPECT_FALSE(initial_task_was_canceled);
    }
    EXPECT_TRUE(initial_task_was_canceled);
}

UTEST(Task, AutoCancelOnAssignInvalid) {
    bool initial_task_was_canceled = false;

    auto task = engine::AsyncNoTracing([&initial_task_was_canceled] {
        engine::InterruptibleSleepFor(utest::kMaxTestWaitTime);
        EXPECT_TRUE(engine::current_task::IsCancelRequested());
        initial_task_was_canceled = engine::current_task::IsCancelRequested();
    });
    engine::Yield();
    EXPECT_FALSE(task.IsFinished());
    EXPECT_FALSE(initial_task_was_canceled);

    task = {};
    EXPECT_FALSE(task.IsValid());
    EXPECT_TRUE(initial_task_was_canceled);
}

UTEST(Task, AutoCancelOnMoveAssign) {
    bool initial_task_was_cancelled = false;
    auto task = engine::AsyncNoTracing([&initial_task_was_cancelled] {
        engine::InterruptibleSleepFor(utest::kMaxTestWaitTime);
        EXPECT_TRUE(engine::current_task::IsCancelRequested());
        initial_task_was_cancelled = engine::current_task::IsCancelRequested();
    });
    engine::Yield();
    EXPECT_FALSE(task.IsFinished());
    EXPECT_FALSE(initial_task_was_cancelled);

    bool was_invoked = false;
    task = engine::AsyncNoTracing([&was_invoked] { was_invoked = true; });
    EXPECT_TRUE(initial_task_was_cancelled);
    EXPECT_EQ(was_invoked, task.IsFinished());
    EXPECT_TRUE(task.IsValid());
    engine::Yield();
    EXPECT_TRUE(was_invoked);
    EXPECT_TRUE(task.IsFinished());
    EXPECT_TRUE(task.IsValid());
}

UTEST(Task, MoveConstructor) {
    bool initial_task_was_cancelled = false;
    {
        auto task = engine::AsyncNoTracing([&initial_task_was_cancelled] {
            engine::InterruptibleSleepFor(utest::kMaxTestWaitTime);
            EXPECT_TRUE(engine::current_task::IsCancelRequested());
            initial_task_was_cancelled = engine::current_task::IsCancelRequested();
        });
        engine::Yield();
        EXPECT_FALSE(task.IsFinished());
        EXPECT_FALSE(initial_task_was_cancelled);

        auto task_new = std::move(task);
        // NOLINTNEXTLINE(clang-analyzer-cplusplus.Move, bugprone-use-after-move)
        EXPECT_FALSE(task.IsValid());
        EXPECT_TRUE(task_new.IsValid());
        EXPECT_FALSE(initial_task_was_cancelled);
    }
    EXPECT_TRUE(initial_task_was_cancelled);
}

UTEST(Task, Get) {
    auto result = engine::AsyncNoTracing([] { return 12; }).Get();
    EXPECT_EQ(12, result);
}

UTEST(Task, GetVoid) {
    UEXPECT_NO_THROW(engine::AsyncNoTracing([] { return; }).Get());
}

UTEST(Task, GetException) {
    UEXPECT_THROW(engine::AsyncNoTracing([] { throw std::runtime_error("123"); }).Get(), std::runtime_error);
}

UTEST(Task, GetCancel) {
    auto task = engine::AsyncNoTracing([] {
        engine::InterruptibleSleepFor(utest::kMaxTestWaitTime);
        EXPECT_TRUE(engine::current_task::IsCancelRequested());
    });
    engine::Yield();
    task.RequestCancel();
    UEXPECT_NO_THROW(task.Get());
}

UTEST(Task, GetCancelWithPoint) {
    auto task = engine::AsyncNoTracing([] {
        engine::InterruptibleSleepFor(utest::kMaxTestWaitTime);
        engine::current_task::CancellationPoint();
        ADD_FAILURE() << "Task ran past cancellation point";
    });
    engine::Yield();
    task.RequestCancel();
    UEXPECT_THROW(task.Get(), engine::TaskCancelledException);
}

UTEST(Task, CancelWaiting) {
    std::atomic<bool> is_subtask_started{false};

    auto task = engine::AsyncNoTracing([&] {
        auto subtask = engine::AsyncNoTracing([&] {
            is_subtask_started = true;
            engine::InterruptibleSleepFor(utest::kMaxTestWaitTime);
            EXPECT_TRUE(engine::current_task::IsCancelRequested());
        });
        UEXPECT_THROW(subtask.Wait(), engine::WaitInterruptedException);
    });

    while (!is_subtask_started) {
        engine::Yield();
    }
}

UTEST(Task, GetInvalidatesTask) {
    auto task = engine::AsyncNoTracing([] {});
    ASSERT_TRUE(task.IsValid());
    UEXPECT_NO_THROW(task.Get());
    EXPECT_FALSE(task.IsValid());
}

UTEST(Task, GetStackSize) {
    static constexpr size_t kMinimalStackSize = 1;

    EXPECT_GE(engine::current_task::GetStackSize(), kMinimalStackSize);
}

UTEST_MT(Task, MultiWait, 4) {
    constexpr size_t kWaitingTasksCount = 4;
    const auto test_deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);

    engine::SingleConsumerEvent event;
    auto shared_task = utils::TaskBuilder{}.NoTracing().Background().BuildShared([&event, test_deadline] {
        EXPECT_TRUE(event.WaitForEventUntil(test_deadline));
    });

    engine::Mutex mutex;
    engine::ConditionVariable cv;
    size_t tasks_started = 0;

    std::vector<engine::TaskWithResult<void>> tasks;
    tasks.reserve(kWaitingTasksCount);
    for (size_t i = 0; i < kWaitingTasksCount; ++i) {
        tasks.push_back(engine::AsyncNoTracing([&shared_task, &mutex, &cv, &tasks_started, test_deadline]() {
            {
                const std::lock_guard<engine::Mutex> lock{mutex};
                tasks_started++;
                cv.NotifyOne();
            }

            shared_task.WaitUntil(test_deadline);
        }));
    }

    std::unique_lock<engine::Mutex> lock{mutex};
    ASSERT_TRUE(cv.WaitUntil(lock, test_deadline, [&tasks_started] { return tasks_started == kWaitingTasksCount; }));
    event.Send();

    for (auto& task : tasks) {
        task.Get();
    }
}

TEST(Task, CoroStackSizeSet) {
    engine::TaskProcessorPoolsConfig config{};
    config.coro_stack_size = 256 * 1024 + 123;
    engine::RunStandalone(1, config, []() {
        const auto expected_stack_size =
            (256 * 1024) + /* The size should be rounded up to the page size */
            utils::sys_info::GetPageSize();
        ASSERT_EQ(engine::current_task::GetStackSize(), expected_stack_size);
    });
}

// ASAN has issues with stacks of more than ~4MB, so we use 3MB stacks here
TEST(Task, UseMediumStack) {
    engine::TaskProcessorPoolsConfig config{};
    config.coro_stack_size = 3 * 1024 * 1024ULL;
    engine::RunStandalone(1, config, []() {
        std::array<volatile unsigned char, 1024 * 1024ULL> dummy_data{};
        for (auto& byte : dummy_data) {
            byte = 42;
        }
    });
}

// Flaky due to the https://github.com/llvm/llvm-project/issues/54493
TEST(Task, DISABLED_UseLargeStack) {
    engine::TaskProcessorPoolsConfig config{};
    config.coro_stack_size = 8 * 1024 * 1024ULL;
    engine::RunStandalone(1, config, []() {
        std::array<volatile unsigned char, 7 * 1024 * 1024ULL> dummy_data{};
        for (auto& byte : dummy_data) {
            byte = 12;
        }
    });
}

// This test doesn't really test anything on its own, but shows how bad locking
// in glibc dl_iterate_phdr is when multiple threads are
// unwinding simultaneously.
//
// sudo perf stat -e 'syscalls:sys_enter_futex' ./userver-core-unittest
//     --gtest_filter='Task.ExceptionStorm'
//
// We use this manually to validate that our caching override
// of dl_iterate_phdr (see exception_hacks.cpp) fixes the issue.
UTEST_MT(Task, ExceptionStorm, 8) {
    std::vector<engine::TaskWithResult<void>> tasks;
    tasks.reserve(8);

    for (std::size_t i = 0; i < 8; ++i) {
        tasks.push_back(engine::AsyncNoTracing([] {
            for (std::size_t i = 0; i < 1'000; ++i) {
                try {
                    throw std::runtime_error{"42"};
                } catch (const std::exception&) {
                }
            }
        }));
    }

    for (auto& task : tasks) {
        task.Get();
    }
}

UTEST(Task, WithLastContextOwnerInEvThreadResultIsStillDestroyedInWorkerThread) {
    struct IMustBeDestroyedInWorkerThread final {
        ~IMustBeDestroyedInWorkerThread() { EXPECT_TRUE(engine::current_task::IsTaskProcessorThread()); }
    };

    {
        const auto deadline = engine::Deadline::FromDuration(100ms);
        auto task = engine::AsyncNoTracing([deadline] {
            // Here we set up a timer, which will become the last context owner.
            engine::current_task::SetDeadline(deadline);
            return IMustBeDestroyedInWorkerThread{};
        });
        task.Wait();
    }
    // Task's context is still alive at this point,
    // the last owner is a deadline timer in ev-thread.

    // There's no way to synchronize with timer here, this is the best we've got.
    // With a single ev-thread this is actually sufficient, otherwise
    // false-negatives are possible.
    engine::SleepFor(200ms);
}

UTEST(Task, SyncCancelAndWait) {
    auto task = engine::AsyncNoTracing([] { return 1; });
    engine::Yield();

    task.SyncCancel();
    task.Get();
}

USERVER_NAMESPACE_END
