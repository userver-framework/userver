#include <userver/engine/single_use_event.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <vector>

#include <userver/concurrent/mpsc_queue.hpp>
#include <userver/engine/async.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/engine/task/current_task.hpp>
#include <userver/engine/task/task_with_result.hpp>
#include <userver/engine/wait_any.hpp>
#include <userver/utest/utest.hpp>
#include <userver/utils/async.hpp>
#include <userver/utils/fixed_array.hpp>

using namespace std::chrono_literals;

USERVER_NAMESPACE_BEGIN

namespace {

constexpr std::size_t kSendCancelRaceIterations = 100;

}  // namespace

TEST(SingleUseEvent, UnusedEvent) { const engine::SingleUseEvent event; }

UTEST(SingleUseEvent, IsReady) {
    engine::SingleUseEvent event;
    event.Send();
    EXPECT_TRUE(event.IsReady());
    EXPECT_TRUE(event.IsReady());

    EXPECT_EQ(event.WaitUntil(engine::Deadline{}), engine::FutureStatus::kReady);
    EXPECT_TRUE(event.IsReady());
}

UTEST(SingleUseEvent, WaitAndSend) {
    engine::SingleUseEvent event;
    auto task = engine::AsyncNoTracing([&] { UEXPECT_NO_THROW(event.Wait()); });

    engine::Yield();  // force a context switch to 'task'
    EXPECT_FALSE(task.IsFinished());

    event.Send();
    UEXPECT_NO_THROW(task.WaitFor(utest::kMaxTestWaitTime));
}

UTEST(SingleUseEvent, SendAndWait) {
    engine::SingleUseEvent event;
    std::atomic<bool> is_event_sent{false};

    auto task = engine::AsyncNoTracing([&] {
        while (!is_event_sent) {
            engine::Yield();
        }
        UEXPECT_NO_THROW(event.Wait());
    });

    event.Send();
    is_event_sent = true;

    UEXPECT_NO_THROW(task.WaitFor(utest::kMaxTestWaitTime));
}

UTEST(SingleUseEvent, Sample) {
    /// [Wait and destroy]
    engine::TaskWithResult<void> sender;
    {
        engine::SingleUseEvent event;
        sender = utils::Async("sender", [&event] { event.Send(); });

        event.WaitNonCancellable();  // will be woken up by 'Send()' above

        // 'event' is destroyed here. Note that 'Send' might continue executing, but
        // it will still complete safely.
    }
    /// [Wait and destroy]
    sender.Get();
}

UTEST_MT(SingleUseEvent, SimpleTaskQueue, 5) {
    struct SimpleTask final {
        std::uint64_t request;
        std::uint64_t response;
        engine::SingleUseEvent completion;
    };

    const auto task_queue = concurrent::MpscQueue<SimpleTask*>::Create();
    const auto producer = task_queue->GetMultiProducer();
    const auto consumer = task_queue->GetConsumer();

    std::atomic<bool> keep_running_server{true};

    // Clients must not rely on the main test task resuming to flip a stop flag:
    // pinning queues can keep the main task behind a busy worker-local queue.
    const auto test_deadline = engine::Deadline::FromDuration(50ms);
    std::vector<engine::TaskWithResult<void>> client_tasks;
    client_tasks.reserve(engine::current_task::GetWorkerCount() - 1);

    for (std::size_t i = 0; i < engine::current_task::GetWorkerCount() - 1; ++i) {
        client_tasks.push_back(utils::Async("client", [&, i] {
            std::uint64_t request = i;

            while (!test_deadline.IsReached()) {
                SimpleTask task{request, {}, {}};
                ASSERT_TRUE(producer.PushNoblock(&task));
                task.completion.WaitNonCancellable();
                EXPECT_EQ(task.response, task.request * 2);
                request += engine::current_task::GetWorkerCount();
                // `task` is destroyed here, with SingleConsumerEvent UB would occur
            }
        }));
    }

    auto server_task = utils::Async("server", [&] {
        while (keep_running_server) {
            SimpleTask* task{};
            if (!consumer.PopNoblock(task)) {
                // Avoid burning the worker forever while pinned client tasks are
                // waiting for their own worker-local queues to make progress.
                engine::Yield();
                continue;
            }

            task->response = task->request * 2;
            task->completion.Send();
        }
    });

    for (auto& task : client_tasks) {
        task.Get();
    }
    keep_running_server = false;
    server_task.Get();
}

UTEST(SingleUseEvent, Cancellation) {
    engine::SingleUseEvent event;

    auto waiter = engine::CriticalAsyncNoTracing([&event] {
        const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
        EXPECT_EQ(event.WaitUntil(deadline), engine::FutureStatus::kCancelled);
        UEXPECT_THROW(event.Wait(), engine::WaitInterruptedException);
        return engine::current_task::ShouldCancel();
    });

    waiter.SyncCancel();
    UEXPECT_NO_THROW(EXPECT_TRUE(waiter.Get()));
}

UTEST(SingleUseEvent, Deadline) {
    engine::SingleUseEvent event;

    auto waiter = engine::AsyncNoTracing([&event] {
        const auto deadline = engine::Deadline::FromDuration(10ms);
        EXPECT_EQ(event.WaitUntil(deadline), engine::FutureStatus::kTimeout);
        return deadline.IsReached();
    });

    UEXPECT_NO_THROW(EXPECT_TRUE(waiter.Get()));
}

UTEST_MT(SingleUseEvent, SendWaitRace, 2) {
    const auto test_deadline = engine::Deadline::FromDuration(100ms);

    while (!test_deadline.IsReached()) {
        engine::SingleUseEvent event;

        auto waiter = engine::CriticalAsyncNoTracing([&event] {
            std::this_thread::yield();
            return event.WaitUntil(engine::Deadline{});
        });

        std::this_thread::yield();
        event.Send();
        ASSERT_EQ(waiter.Get(), engine::FutureStatus::kReady);
    }
}

UTEST(SingleUseEvent, SendBeforeCancel) {
    engine::SingleUseEvent event;
    auto waiter = engine::CriticalAsyncNoTracing([&event] {
        return event.WaitUntil(engine::Deadline::FromDuration(utest::kMaxTestWaitTime));
    });

    event.Send();
    waiter.WaitFor(utest::kMaxTestWaitTime);
    ASSERT_TRUE(waiter.IsFinished());
    waiter.RequestCancel();

    EXPECT_EQ(waiter.Get(), engine::FutureStatus::kReady);
}

UTEST(SingleUseEvent, CancelBeforeSend) {
    engine::SingleUseEvent event;
    auto waiter = engine::CriticalAsyncNoTracing([&event] {
        return event.WaitUntil(engine::Deadline::FromDuration(utest::kMaxTestWaitTime));
    });

    waiter.SyncCancel();
    event.Send();

    EXPECT_EQ(waiter.Get(), engine::FutureStatus::kCancelled);
}

UTEST_MT(SingleUseEvent, SendCancelRace, 3) {
    for (std::size_t iteration = 0; iteration < kSendCancelRaceIterations; ++iteration) {
        engine::SingleUseEvent event;

        auto waiter = engine::CriticalAsyncNoTracing([&event] {
            std::this_thread::yield();
            return event.WaitUntil(engine::Deadline{});
        });

        auto canceller = engine::CriticalAsyncNoTracing([&waiter] {
            std::this_thread::yield();
            waiter.RequestCancel();
        });

        std::this_thread::yield();
        event.Send();

        UASSERT_NO_THROW(canceller.Get());

        const auto status = waiter.Get();
        ASSERT_TRUE(status == engine::FutureStatus::kReady || status == engine::FutureStatus::kCancelled);
    }
}

namespace {

// The param tells which event to notify.
class SingleUseEventWaitAny : public testing::TestWithParam<std::size_t> {};

constexpr std::size_t kEventCount = 3;

}  // namespace

INSTANTIATE_UTEST_SUITE_P(
    /*no prefix*/,
    SingleUseEventWaitAny,
    ::testing::Range(std::size_t{0}, kEventCount)
);

UTEST_P(SingleUseEventWaitAny, Basic) {
    const auto event_to_notify = GetParam();
    auto events = utils::FixedArray<engine::SingleUseEvent>(kEventCount);

    auto notifier = engine::AsyncNoTracing([&events, event_to_notify] {
        engine::SleepFor(50ms);
        events[event_to_notify].Send();
    });

    const auto wait_result = engine::WaitAnyFor(utest::kMaxTestWaitTime, events);
    EXPECT_EQ(wait_result, event_to_notify);

    UEXPECT_NO_THROW(notifier.Get());
}

UTEST_P_MT(SingleUseEventWaitAny, WaitSendRace, 2) {
    const auto event_to_notify = GetParam();
    const auto test_deadline = engine::Deadline::FromDuration(50ms);

    while (!test_deadline.IsReached()) {
        auto events = utils::FixedArray<engine::SingleUseEvent>(kEventCount);

        auto notifier = engine::AsyncNoTracing([&events, event_to_notify] {
            std::this_thread::yield();
            events[event_to_notify].Send();
        });

        std::this_thread::yield();
        const auto index = engine::WaitAny(events);
        ASSERT_EQ(index, event_to_notify);

        UASSERT_NO_THROW(notifier.Get());
    }
}

UTEST_P(SingleUseEventWaitAny, SendBeforeCancel) {
    const auto event_to_notify = GetParam();
    auto events = utils::FixedArray<engine::SingleUseEvent>(kEventCount);
    auto waiter = engine::CriticalAsyncNoTracing([&events] {
        return engine::WaitAnyFor(utest::kMaxTestWaitTime, events);
    });

    events[event_to_notify].Send();
    waiter.WaitFor(utest::kMaxTestWaitTime);
    ASSERT_TRUE(waiter.IsFinished());
    waiter.RequestCancel();

    EXPECT_EQ(waiter.Get(), event_to_notify);
}

UTEST_P(SingleUseEventWaitAny, CancelBeforeSend) {
    const auto event_to_notify = GetParam();
    auto events = utils::FixedArray<engine::SingleUseEvent>(kEventCount);
    auto waiter = engine::CriticalAsyncNoTracing([&events] {
        const auto result = engine::WaitAnyFor(utest::kMaxTestWaitTime, events);
        EXPECT_TRUE(engine::current_task::ShouldCancel());
        return result;
    });

    waiter.SyncCancel();
    events[event_to_notify].Send();

    EXPECT_FALSE(waiter.Get().has_value());
}

UTEST_P_MT(SingleUseEventWaitAny, SendCancelRace, 3) {
    const auto event_to_notify = GetParam();

    for (std::size_t iteration = 0; iteration < kSendCancelRaceIterations; ++iteration) {
        auto events = utils::FixedArray<engine::SingleUseEvent>(kEventCount);

        auto waiter = engine::CriticalAsyncNoTracing([&events] {
            std::this_thread::yield();
            return engine::WaitAny(events);
        });

        auto canceller = engine::CriticalAsyncNoTracing([&waiter] {
            std::this_thread::yield();
            waiter.RequestCancel();
        });

        std::this_thread::yield();
        events[event_to_notify].Send();

        UASSERT_NO_THROW(canceller.Get());

        const auto status = waiter.Get();
        ASSERT_TRUE(!status.has_value() || status == event_to_notify);
    }
}

USERVER_NAMESPACE_END
