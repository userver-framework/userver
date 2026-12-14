#include <gtest/gtest.h>

#include <chrono>
#include <utility>

#include <engine/impl/non_cancellable_awaiter.hpp>
#include <engine/impl/task_context_accessor.hpp>
#include <engine/task/sleep_state.hpp>
#include <engine/task/task_context.hpp>
#include <userver/engine/async.hpp>
#include <userver/engine/single_use_event.hpp>
#include <userver/engine/sleep.hpp>

#include <userver/engine/task/cancel.hpp>
#include <userver/engine/task/task_base.hpp>
#include <userver/utest/utest.hpp>
#include <userver/utils/impl/internal_tag.hpp>

USERVER_NAMESPACE_BEGIN

// TAXICOMMON-347 -- Task closure gets destroyed in TaskProcessor::ProcessTasks.
//
// The task was detached (no coroutine ownership) and it got cancelled as
// the processor shut down. As the task hasn't started yet, we invoked the fast
// path that did not acquire a coroutine, and payload was destroyed in
// an unexpected context.
namespace {
class DtorInCoroChecker final {
public:
    ~DtorInCoroChecker() { EXPECT_TRUE(engine::current_task::IsTaskProcessorThread()); }
};

// TAXICOMMON-4406 -- Wait list notification before cleanup gets lost
//
// The task had been woken up by a deadline timer and got notified by a wait
// list in the process of housekeeping. This notification was not accounted as a
// wakeup source because wakeup source was calculated early.
struct WaitListRaceSimulator final : public engine::impl::WeakAwaitable {
    // cannot use passed deadline because of fast path
    WaitListRaceSimulator() = default;

    bool IsReady() const noexcept override { return false; }

    void TryAppendAwaiter(engine::impl::AwaiterPtr& awaiter, std::uintptr_t context) override {
        awaiter_ = std::move(awaiter);
        context_ = context;

        // wake up immediately
        auto& current = engine::current_task::GetCurrentTaskContext();
        UASSERT(awaiter_.get() == static_cast<engine::impl::Awaiter*>(&current));
        engine::impl::TaskContext::Wakeup(
            boost::intrusive_ptr<engine::impl::TaskContext>{&current},
            engine::impl::TaskContext::WakeupSource::kDeadlineTimer,
            static_cast<engine::impl::Epoch>(context)
        );
    }

    engine::impl::AwaiterPtr RemoveAwaiter(engine::impl::Awaiter& awaiter, std::uintptr_t context) noexcept override {
        UASSERT(awaiter_.get() == &awaiter);
        UASSERT(context_ == context);

        // simulate wait list notification before cleanup
        engine::impl::NotifyAndDispose(std::move(awaiter_), context_);
        return nullptr;
    }

private:
    engine::impl::AwaiterPtr awaiter_;
    std::uintptr_t context_{0};
};

// Models a notifier that has taken the awaiter out of the wait list and has
// been preempted before calling NotifyAndDispose.
class DelayedNotification final : public engine::impl::WeakAwaitable {
public:
    bool IsReady() const noexcept override { return false; }

    void TryAppendAwaiter(engine::impl::AwaiterPtr& awaiter, std::uintptr_t context) override {
        awaiter_ = std::move(awaiter);
        context_ = context;
        registered_.Send();
    }

    engine::impl::AwaiterPtr RemoveAwaiter(engine::impl::Awaiter&, std::uintptr_t) noexcept override { return {}; }

    void WaitForRegistration() { registered_.Wait(); }

    void Notify() { engine::impl::NotifyAndDispose(std::move(awaiter_), context_); }

private:
    engine::SingleUseEvent registered_;
    engine::impl::AwaiterPtr awaiter_;
    std::uintptr_t context_{0};
};

constexpr size_t kWorkerThreads = 1;

}  // namespace

UTEST_MT(TaskContext, FinishAwaiterRunsOutsideCoroutine, kWorkerThreads) {
    engine::SingleUseEvent notified;
    auto task = engine::AsyncNoTracing([] {});
    auto& awaitable = task.GetAwaitableToken().GetAwaitable(utils::impl::InternalTag{});
    engine::impl::AppendNonCancellableAwaiter(awaitable, [&notified]() noexcept {
        EXPECT_EQ(engine::current_task::GetCurrentTaskContextUnchecked(), nullptr);
        notified.Send();
    });
    notified.WaitNonCancellable();
    task.Get();
}

UTEST_MT(TaskContext, DetachedAndCancelledOnStart, kWorkerThreads) {
    auto task = engine::AsyncNoTracing([checker = DtorInCoroChecker()] { FAIL() << "Cancelled task started"; });
    task.RequestCancel();
    engine::DetachUnscopedUnsafe(std::move(task));
}

UTEST_MT(TaskContext, DetachedAndCancelledOnStartWithWrappedCall, kWorkerThreads) {
    auto task = engine::AsyncNoTracing([](auto&&) { FAIL() << "Cancelled task started"; }, DtorInCoroChecker());
    task.RequestCancel();
    engine::DetachUnscopedUnsafe(std::move(task));
}

UTEST(TaskContext, WaitInterruptedReason) {
    auto long_task = engine::AsyncNoTracing([] { engine::InterruptibleSleepFor(std::chrono::seconds{5}); });
    auto waiter = engine::AsyncNoTracing([&] {
        auto reason = engine::TaskCancellationReason::kNone;
        try {
            long_task.Get();
        } catch (const engine::WaitInterruptedException& ex) {
            reason = ex.Reason();
        }
        EXPECT_EQ(engine::TaskCancellationReason::kUserRequest, reason);
    });

    engine::Yield();
    ASSERT_EQ(engine::Task::State::kSuspended, waiter.GetState());
    waiter.RequestCancel();
    waiter.Get();
}

UTEST(TaskContext, WaitListWakeupRace) {
    auto& context = engine::current_task::GetCurrentTaskContext();

    WaitListRaceSimulator awaitable;
    EXPECT_EQ(context.Sleep(awaitable, engine::Deadline{}), engine::impl::TaskContext::WakeupSource::kNotify);
}

UTEST_MT(TaskContext, LateNotificationDoesNotRequeueCompletedTask, kWorkerThreads) {
    auto task = engine::AsyncNoTracing([] { engine::InterruptibleSleepUntil(engine::Deadline::Passed()); });
    task.Wait();

    auto context = engine::impl::TaskContextAccessor::GetContext(task);
    const auto epoch = context->GetEpoch();
    engine::impl::TaskContext::Wakeup(std::move(context), engine::impl::TaskContext::WakeupSource::kNotify, epoch);

    EXPECT_EQ(task.GetState(), engine::Task::State::kCompleted);
}

UTEST_MT(TaskContext, NotificationOutlivesCancelledWaiter, kWorkerThreads) {
    DelayedNotification notification;
    {
        auto task = engine::AsyncNoTracing([&notification] {
            auto& current = engine::current_task::GetCurrentTaskContext();
            EXPECT_EQ(current.Sleep(notification, {}), engine::impl::TaskContext::WakeupSource::kCancelRequest);
        });
        notification.WaitForRegistration();
        task.RequestCancel();
        task.Get();
    }
    notification.Notify();
}

USERVER_NAMESPACE_END
