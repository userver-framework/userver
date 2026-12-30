#include "task_context.hpp"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <string_view>
#include <utility>

#include <fmt/format.h>
#include <boost/exception/diagnostic_information.hpp>

#include <engine/coro/pool.hpp>
#include <engine/coro/stack_usage_monitor.hpp>
#include <userver/compiler/impl/tls.hpp>
#include <userver/compiler/impl/tsan.hpp>
#include <userver/compiler/thread_local.hpp>
#include <userver/engine/exception.hpp>
#include <userver/engine/impl/task_context_factory.hpp>
#include <userver/engine/task/cancel.hpp>
#include <userver/logging/log.hpp>
#include <userver/logging/stacktrace_cache.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/fast_scope_guard.hpp>
#include <userver/utils/underlying_value.hpp>

#include <engine/deadlock_detector.hpp>
#include <engine/ev/thread_pool.hpp>
#include <engine/impl/future_utils.hpp>
#include <engine/impl/generic_wait_list.hpp>
#include <engine/task/coro_unwinder.hpp>
#include <engine/task/cxxabi_eh_globals.hpp>
#include <engine/task/task_processor.hpp>
#include <engine/task/worker_handoff_scope.hpp>

USERVER_NAMESPACE_BEGIN

namespace engine {

namespace current_task {
namespace {

compiler::ThreadLocal current_task_context_ptr = []() -> engine::impl::TaskContext* { return nullptr; };

void SetCurrentTaskContext(engine::impl::TaskContext* context) {
    auto local_task_context_ptr = current_task_context_ptr.Use();
    UASSERT(!*local_task_context_ptr || !context);
    *local_task_context_ptr = context;
}

}  // namespace

engine::impl::TaskContext& GetCurrentTaskContext() noexcept {
    auto current_task_context = current_task_context_ptr.Use();
    if (!*current_task_context) {
        // AbortWithStacktrace MUST be a separate function! Putting the body of this
        // function into GetCurrentTaskContext() clobbers too many registers and
        // compiler decides to use stack memory in GetCurrentTaskContext(). This
        // leads to slowdown of GetCurrentTaskContext(). In particular Mutex::lock()
        // slows down on ~25%.
        utils::AbortWithStacktrace(
            "current_task::GetCurrentTaskContext() has been called "
            "outside of coroutine context"
        );
    }
    return **current_task_context;
}

engine::impl::TaskContext* GetCurrentTaskContextUnchecked() noexcept {
    auto current_task_context = current_task_context_ptr.Use();
    return *current_task_context;
}

}  // namespace current_task

namespace impl {

[[noreturn]] void ReportDeadlock() { UINVARIANT(false, "Coroutine attempted to wait for itself"); }

namespace {

// A task can realistically accumulate 2^31 unmatched local decrements. Reaching 2^63 is impractical.
constexpr bool kUseLocalReferences = sizeof(std::size_t) >= sizeof(std::uint64_t);

// Start halfway through the range so the reserve can grow or shrink over the task's lifetime.
constexpr std::size_t kInitialLocalReferenceReserve = (std::numeric_limits<std::size_t>::max() / 2) + 1;

auto ReadableTaskId(const TaskContext* task) noexcept { return logging::HexShort(task ? task->GetTaskId() : 0); }

class CurrentCoroutineScope final {
public:
    explicit CurrentCoroutineScope(TaskContext& context, EhGlobals& eh_store)
        : eh_store_(eh_store)
    {
        current_task::SetCurrentTaskContext(&context);
        ExchangeEhGlobals(eh_store_);
    }

    ~CurrentCoroutineScope() {
        ExchangeEhGlobals(eh_store_);
        current_task::SetCurrentTaskContext(nullptr);
    }

private:
    EhGlobals& eh_store_;
};

constexpr SleepState MakeNextEpochSleepState(SleepState current) {
    return {SleepFlags::kNone, Epoch{utils::UnderlyingValue(current.epoch) + 1}};
}

[[noreturn]] void AbortWithCurrentException(std::string_view prefix) noexcept {
    try {
        const auto details = boost::current_exception_diagnostic_information();
        utils::AbortWithStacktrace(fmt::format("{}: {}", prefix, details));
    } catch (...) {
        utils::AbortWithStacktrace(prefix);
    }
}

}  // namespace

void TaskContextDeleter::operator()(TaskContext* task_context) noexcept {
    UASSERT(task_context);
    task_context->ResetPayload();
    std::destroy_at(task_context);
    DeleteFusedTaskContext(reinterpret_cast<std::byte*>(task_context));
}

TaskContext::TaskContext(
    TaskProcessor& task_processor,
    Task::Importance importance,
    Task::WaitMode wait_type,
    Deadline deadline,
    TaskInheritedVariablePriority inherited_variables_priority,
    utils::impl::WrappedCallBase& payload
)
    : Awaiter(Awaiter::StaticType::kTaskContext),
      task_processor_(task_processor),
      task_counter_token_(task_processor_.GetTaskCounter()),
      is_critical_(importance == Task::Importance::kCritical),
      cancel_deadline_(deadline),
      finish_awaiters_(wait_type),
      payload_(&payload)
{
    UASSERT(payload_);

    // Inherit the task-inherited variables from the parent synchronously, while they still exist.
    local_storage_.emplace();
    if (auto* current_task_context = current_task::GetCurrentTaskContextUnchecked()) {
        local_storage_->InheritFrom(*current_task_context->local_storage_, inherited_variables_priority);
    }

    LOG_TRACE()
        << "task with task_id=" << ReadableTaskId(current_task::GetCurrentTaskContextUnchecked())
        << " created task with task_id=" << ReadableTaskId(this) << logging::LogExtra::Stacktrace();
}

TaskContext::~TaskContext() noexcept {
    LOG_TRACE() << "Task with task_id=" << ReadableTaskId(this) << " stopped" << logging::LogExtra::Stacktrace();
    UASSERT(magic_ == kMagic);

    UASSERT(state_ == Task::State::kNew || IsFinished());

    UASSERT(payload_ == nullptr);
}

utils::impl::WrappedCallBase& TaskContext::GetPayload() noexcept {
    UASSERT(state_.load(std::memory_order_relaxed) == Task::State::kCompleted);
    UASSERT(payload_);
    return *payload_;
}

bool TaskContext::IsCurrent() const noexcept { return this == current_task::GetCurrentTaskContextUnchecked(); }

bool TaskContext::IsCritical() const noexcept {
    // running tasks must not be susceptible to overload
    // e.g. we might need to run coroutine to cancel it
    return WasStartedAsCritical() || coro_;
}

bool TaskContext::IsSharedWaitAllowed() const { return finish_awaiters_->IsShared(); }

bool TaskContext::IsFinished() const noexcept { return finish_awaiters_->IsSignaled(); }

FutureStatus TaskContext::WaitUntil(Deadline deadline) const noexcept {
    // try to avoid ctx switch if possible
    static_assert(noexcept(IsFinished()));
    if (IsFinished()) {
        return FutureStatus::kReady;
    }

    static_assert(noexcept(current_task::GetCurrentTaskContext()));
    auto& current = current_task::GetCurrentTaskContext();

    std::optional<engine::deadlock_detector::WaitScope> scope;
    if (!deadline.IsReachable()) {
        scope.emplace(*this);
    }

    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
    auto& target = const_cast<TaskContext&>(*this);

    try {
        const auto wakeup_source = current.Sleep(target, deadline);
        return ToFutureStatus(wakeup_source);
    } catch (...) {
        // We cannot just refuse to wait because of the lifetime guarantees for tasks and their data.
        utils::AbortWithStacktrace(
            "Unexpected exception from Sleep: " + boost::current_exception_diagnostic_information()
        );
    }
}

void TaskContext::Start() noexcept {
    if (ClaimWakeup(WakeupSource::kBootstrap, Epoch{0})) {
        // Acquire the coroutine's reserve together with the initial queue reference.
        local_references_ = kInitialLocalReferenceReserve;
        AddReferences(local_references_ + 1);
        task_processor_.Schedule(boost::intrusive_ptr<TaskContext>{this, /*add_ref=*/false});
    }
}

void TaskContext::DoStep(boost::intrusive_ptr<TaskContext>&& self) noexcept {
    UASSERT(self == this);
    UASSERT(!IsFinished());

    if (!coro_) {
        try {
            coro_ = task_processor_.GetCoroutine();
        } catch (...) {
            // Seems we're out of memory
            ResetPayload();
            cancellation_reason_ = TaskCancellationReason::kOOM;
            pending_final_state_ = Task::State::kCancelled;
            FinishTask(std::move(self));
            return;
        }

        PrepareTaskForFirstRun();
    }

    // Report the failure after CurrentCoroutineScope restores the worker's exception state.
    std::exception_ptr uncaught;
    {
        const CurrentCoroutineScope current_coroutine_scope(*this, eh_globals_);
        try {
            SetState(Task::State::kRunning);
            auto& coro_ref = *coro_;
            coro_ref(this);
        } catch (...) {
            uncaught = std::current_exception();
        }
    }

    if (uncaught) {
        try {
            std::rethrow_exception(uncaught);
        } catch (...) {
            AbortWithCurrentException("An exception escaped from the task coroutine");
        }
    }

    switch (yield_reason_) {
        case YieldReason::kTaskComplete:
            FinishTask(std::move(self));
            break;
        case YieldReason::kTaskWaiting:
            FinishSuspending(std::move(self));
            break;
        case YieldReason::kNone:
            utils::AbortWithStacktrace("invalid yield reason");
    }
}

void TaskContext::PrepareTaskForFirstRun() noexcept {
    // A wakeup before Start() can enqueue the task with just the worker's reference.
    if (local_references_ == 0) {
        AddReferences(kInitialLocalReferenceReserve);
        local_references_ = kInitialLocalReferenceReserve;
    }

    task_processor_.PrepareTaskForFirstRun(*this);
    ArmCancellationTimer();
}

void TaskContext::FinishTask(boost::intrusive_ptr<TaskContext>&& self) noexcept {
    std::move(coro_).ReturnToPool();
    UASSERT(pending_final_state_ != Task::State::kInvalid);
    if (cancellation_reason_.load(std::memory_order_relaxed) != TaskCancellationReason::kNone) {
        task_processor_.GetTaskCounter().AccountTaskCancel();
    }
    SetState(pending_final_state_);
    deadline_timer_.Finalize();
    {
        const WorkerHandoffScope handoff_scope;
        finish_awaiters_->SetSignalAndNotifyAll();
    }

    const auto unused = std::exchange(local_references_, 0);
    ReleaseReferences(self.detach(), unused + 1);
}

void TaskContext::FinishSuspending(boost::intrusive_ptr<TaskContext>&& self) noexcept {
    SetState(Task::State::kSuspended);
    SleepState::Flags new_flags = SleepFlags::kSleeping;
    if (!IsCancellable()) {
        new_flags |= SleepFlags::kNonCancellable;
    } else if (!sleep_state_.Load<std::memory_order_seq_cst>().flags && IsCancelRequested()) {
        // If Sleep's relaxed epoch reset cleared the cancel flag, RequestCancel's fetch_or precedes the reset
        // in the modification order of sleep_state_. The reset is sequenced before this load, so write-read coherence
        // requires it to read the reset or a later write (https://timsong-cpp.github.io/cppwp/n4861/intro.races#18).
        // The fetch_or is therefore coherence-ordered before the load. Both are seq_cst, so the total SC order
        // preserves that edge (https://timsong-cpp.github.io/cppwp/n4861/atomics.order#3).
        // CAS(cancellation_reason_) -> fetch_or(sleep_state_) -> load(sleep_state_) -> load(cancellation_reason_)
        // The outer edges follow from program order, so IsCancelRequested observes the recorded reason.
        // A cancellation after the reset either leaves a flag for FetchOrFlags or wakes the suspended task.
        new_flags |= SleepFlags::kWakeupByCancelRequest;
    }

    if constexpr (kUseLocalReferences) {
        // Return this worker's reference to the reserve before another worker can resume the task.
        ReleaseLocalReference(std::move(self));
    }

    // After we publish kSleeping, another worker may immediately start the next step.
    auto prev_sleep_state = sleep_state_.FetchOrFlags<std::memory_order_seq_cst>(new_flags);

    UASSERT(!(prev_sleep_state.flags & SleepFlags::kSleeping));
    if (new_flags & SleepFlags::kNonCancellable) {
        prev_sleep_state.flags.Clear({SleepFlags::kWakeupByCancelRequest, SleepFlags::kNonCancellable});
    }

    if (prev_sleep_state.flags || (new_flags & SleepFlags::kWakeupByCancelRequest)) {
        // A wakeup is already pending (e.g. the task woke itself), so this worker owns the rerun.
        const WorkerHandoffScope handoff_scope;
        if constexpr (kUseLocalReferences) {
            task_processor_.Schedule(AcquireLocalReference());
        } else {
            task_processor_.Schedule(std::move(self));
        }
    }
}

bool TaskContext::RequestCancel(TaskCancellationReason reason) noexcept {
    auto expected = TaskCancellationReason::kNone;
    if (cancellation_reason_.compare_exchange_strong(expected, reason)) {
        LOG_TRACE()
            << "task with task_id=" << ReadableTaskId(current_task::GetCurrentTaskContextUnchecked())
            << " cancelled task with task_id=" << ReadableTaskId(this) << logging::LogExtra::Stacktrace();
        Wakeup(boost::intrusive_ptr<TaskContext>{this}, WakeupSource::kCancelRequest, NoEpoch{});
        return true;
    }
    return false;
}

bool TaskContext::IsCancellable() const noexcept { return is_cancellable_; }

bool TaskContext::SetCancellable(bool value) {
    UASSERT(IsCurrent());
    UASSERT(state_ == Task::State::kRunning);

    return std::exchange(is_cancellable_, value);
}

void TaskContext::SetBackground(bool is_background) {
    UASSERT(IsCurrent());
    UASSERT(state_ == Task::State::kRunning);
    is_background_ = is_background;
}

TaskContext::WakeupSource TaskContext::Sleep(WeakAwaitable& awaitable, Deadline deadline) {
    UASSERT(IsCurrent());
    UASSERT(state_ == Task::State::kRunning);
    UASSERT_MSG(
        compiler::impl::AreCoroutineSwitchesAllowed(),
        "Coroutine context switches are forbidden in the current scope, "
        "which is likely working with thread-local variables"
    );

    UASSERT_MSG(!std::exchange(within_sleep_, true), "Recursion in Sleep detected");
    const utils::FastScopeGuard guard{[this]() noexcept {
        UASSERT_MSG(std::exchange(within_sleep_, false), "within_sleep_ should report being in Sleep");
    }};

    const auto new_sleep_state = MakeNextEpochSleepState(sleep_state_.Load<std::memory_order_relaxed>());
    sleep_state_.Store<std::memory_order_relaxed>(new_sleep_state);

    if (ShouldCancel()) {
        return WakeupSource::kCancelRequest;
    }

    const auto sleep_epoch = new_sleep_state.epoch;
    const auto awaiter_context = static_cast<std::uintptr_t>(sleep_epoch);

    auto self = AsAwaiterPtr();
    awaitable.TryAppendAwaiter(self, awaiter_context);
    if (self != nullptr) {
        ReleaseLocalAwaiter(std::move(self));
        return WakeupSource::kNotify;
    }

    const bool has_deadline = deadline.IsReachable() && (!IsCancellable() || deadline < cancel_deadline_);
    if (has_deadline) {
        ArmDeadlineTimer(deadline, sleep_epoch);
    }

    yield_reason_ = YieldReason::kTaskWaiting;
    UASSERT(task_pipe_);

    GetTaskProcessor().HookBeforeSleep(*this);

    auto& task_pipe_ref = *task_pipe_;
    [[maybe_unused]] TaskContext* context = task_pipe_ref().get();

    GetTaskProcessor().HookAfterWakeup(*this);

    UASSERT(context == this);
    UASSERT(state_ == Task::State::kRunning);

    if (has_deadline) {
        ArmCancellationTimer();
    }
    ReleaseLocalAwaiter(awaitable.RemoveAwaiter(*this, awaiter_context));

    const auto sleep_flags = sleep_state_.Load<std::memory_order_acquire>().flags;
    return GetPrimaryWakeupSource(sleep_flags);
}

void TaskContext::ArmDeadlineTimer(Deadline deadline, Epoch sleep_epoch) {
    UASSERT(deadline.IsReachable());
    if (deadline_timer_.WasStarted()) {
        deadline_timer_.RestartWakeup(deadline, sleep_epoch);
    } else {
        deadline_timer_.StartWakeup(
            AcquireLocalReference(),
            task_processor_.EventThreadPool().NextTimerThread(),
            deadline,
            sleep_epoch
        );
    }
}

void TaskContext::ArmCancellationTimer() noexcept {
    if (!cancel_deadline_.IsReachable()) {
        return;
    }

    try {
        if (deadline_timer_.WasStarted()) {
            deadline_timer_.RestartCancel(cancel_deadline_);
        } else {
            deadline_timer_.StartCancel(
                AcquireLocalReference(),
                task_processor_.EventThreadPool().NextTimerThread(),
                cancel_deadline_
            );
        }
    } catch (...) {
        LOG_ERROR() << "Failed to arm the cancellation timer, cancelling the task";
        RequestCancel(TaskCancellationReason::kDeadline);
    }
}

bool TaskContext::ShouldSchedule(SleepState::Flags prev_flags, WakeupSource source) noexcept {
    // The seq_cst updates to sleep_state_ elect a single wakeup per sleep. Only the next Sleep clears its flags.
    // After completion, kSleeping is either clear or still paired with the wakeup source that ran the last step.

    if (!(prev_flags & SleepFlags::kSleeping)) {
        return false;
    }

    if (source == WakeupSource::kCancelRequest) {
        /* Don't wakeup if:
         * 1) kNonCancellable
         * 2) Other WakeupSource is already triggered
         */
        return prev_flags == SleepFlags::kSleeping;
    } else {
        if (prev_flags & SleepFlags::kNonCancellable) {
            /* If there was a cancellation request, but cancellation is blocked,
             * ignore it - we're the first to Schedule().
             */
            prev_flags.Clear({SleepFlags::kNonCancellable, SleepFlags::kWakeupByCancelRequest});
        }

        /* Don't wakeup if:
         * 1) kNonCancellable and zero or more kCancelRequest triggered
         * 2) !kNonCancellable and any other WakeupSource is triggered
         */

        // We're the first to wakeup the baby
        return prev_flags == SleepFlags::kSleeping;
    }
}

Epoch TaskContext::GetEpoch() const noexcept { return sleep_state_.Load<std::memory_order_acquire>().epoch; }

std::uintptr_t TaskContext::GetAwaiterContext() const noexcept { return static_cast<std::uintptr_t>(GetEpoch()); }

std::optional<SleepState> TaskContext::SetSleepStateWakeupSourceForEpoch(WakeupSource source, Epoch epoch) noexcept {
    auto prev_sleep_state = sleep_state_.Load<std::memory_order_relaxed>();

    while (true) {
        if (prev_sleep_state.epoch != epoch) {
            // Epoch changed, wakeup is for some previous sleep
            return std::nullopt;
        }

        auto new_sleep_state = prev_sleep_state;
        new_sleep_state.flags |= static_cast<SleepFlags>(source);

        // 1) thread1: calls context.GetQueueWaitTimepoint()
        // 2) thread1: starts waiting for some task in thread2
        // 3) thread2: wakes up the thread1-coroutine via TaskContext::Wakeup
        // 4) thread2: TaskContext::Wakeup in Schedule() calls context.SetQueueWaitTimepoint()
        //
        // Without std::memory_order_seq_cst in this function TSAN reports a data race at step 4) on
        // a ServerMinimalComponentList.Basic test. Run the test under TSAN multiple times if planning to change.
        if (sleep_state_.CompareExchangeWeak<
                std::memory_order_seq_cst,
                std::memory_order_relaxed>(prev_sleep_state, new_sleep_state))
        {
            return prev_sleep_state;
        }
    }
}

bool TaskContext::ClaimWakeup(WakeupSource source, Epoch epoch) noexcept {
    const auto previous = SetSleepStateWakeupSourceForEpoch(source, epoch);
    return previous && ShouldSchedule(previous->flags, source);
}

void TaskContext::Wakeup(boost::intrusive_ptr<TaskContext>&& self, WakeupSource source, Epoch epoch) noexcept {
    UASSERT(self);
    if (self->ClaimWakeup(source, epoch)) {
        self->task_processor_.Schedule(std::move(self));
    }
}

void TaskContext::Wakeup(boost::intrusive_ptr<TaskContext>&& self, WakeupSource source, NoEpoch) noexcept {
    UASSERT(self);
    UASSERT(source != WakeupSource::kDeadlineTimer);
    UASSERT(source != WakeupSource::kBootstrap);

    // Record early wakeups even before FinishSuspending publishes kSleeping.
    const auto
        prev_sleep_state = self->sleep_state_.FetchOrFlags<std::memory_order_seq_cst>(static_cast<SleepFlags>(source));
    if (ShouldSchedule(prev_sleep_state.flags, source)) {
        self->task_processor_.Schedule(std::move(self));
    }
}

AwaiterPtr TaskContext::AsAwaiterPtr() noexcept {
    UASSERT(IsCurrent());
    return AwaiterPtr{AcquireLocalReference().detach()};
}

void TaskContext::ReleaseLocalAwaiter(AwaiterPtr self) noexcept {
    if (const auto* awaiter = self.release()) {
        UASSERT(awaiter == this);
        ReleaseLocalReference(boost::intrusive_ptr{this, /*add_ref=*/false});
    }
}

boost::intrusive_ptr<TaskContext> TaskContext::AcquireLocalReference() noexcept {
    if constexpr (kUseLocalReferences) {
        --local_references_;
        return boost::intrusive_ptr{this, /*add_ref=*/false};
    } else {
        return boost::intrusive_ptr{this};
    }
}

boost::intrusive_ptr<TaskContext> TaskContext::AcquireReferenceForScheduling() noexcept {
    if (local_references_ != 0) [[likely]] {
        return AcquireLocalReference();
    }

    // Cancellation can enqueue the task before Start() initializes the reserve.
    return boost::intrusive_ptr{this};
}

void TaskContext::ReleaseLocalReference(boost::intrusive_ptr<TaskContext> self) noexcept {
    UASSERT(self);
    if constexpr (kUseLocalReferences) {
        ++self.detach()->local_references_;
    }
}

class TaskContext::YieldReasonGuard {
public:
    explicit YieldReasonGuard(TaskContext& context) noexcept : context_(context) {}

    // The terminal state (completed vs cancelled) is conveyed via pending_final_state_.
    ~YieldReasonGuard() noexcept { context_.yield_reason_ = YieldReason::kTaskComplete; }

private:
    TaskContext& context_;
};

class TaskContext::LocalStorageGuard {
public:
    explicit LocalStorageGuard(TaskContext& context)
        : context_(context)
    {
        UASSERT(context_.local_storage_.has_value());
    }

    ~LocalStorageGuard() {
        // Destroy the variables while the storage is still alive and reachable
        // through GetCurrentStorage: the destructors may sleep, letting
        // arbitrary engine code (e.g. plugin hooks) access task-locals.
        // Calling this from ~Storage during optional::reset would make that
        // access UB.
        context_.local_storage_->DestroyVariables();
        context_.local_storage_.reset();
    }

private:
    TaskContext& context_;
};

class TaskContext::TaskStartStopHookGuard {
public:
    explicit TaskStartStopHookGuard(TaskContext& context) noexcept : context_(context) {
        static_assert(noexcept(context_.GetTaskProcessor().HookTaskStart(context_)));
        context_.GetTaskProcessor().HookTaskStart(context_);
    }

    ~TaskStartStopHookGuard() {
        static_assert(noexcept(context_.GetTaskProcessor().HookTaskStop(context_)));
        context_.GetTaskProcessor().HookTaskStop(context_);
    }

private:
    TaskContext& context_;
};

void TaskContext::CoroFunc(TaskPipe& task_pipe) {
    for (TaskContext* context : task_pipe) {
        // `context` is accessed in gdb, do not rename
        UASSERT(context);
        context->task_pipe_ = &task_pipe;

        {
            // Set yield_reason_ outside ~LocalStorageGuard as Sleep in dtors would otherwise clobber it.
            const YieldReasonGuard yield_reason_guard(*context);
            // Destroy contents of LocalStorage in the coroutine as dtors may want to schedule.
            const LocalStorageGuard local_storage_guard(*context);
            // Drives the task start/stop hooks (trace/profiler plugins) with task-local storage alive.
            const TaskStartStopHookGuard task_start_stop_hook_guard(*context);

            // We only let tasks ran with CriticalAsync enter function body, others
            // get terminated ASAP.
            if (context->IsCancelRequested() && !context->WasStartedAsCritical()) {
                context->SetCancellable(false);
                // It is important to destroy payload here as someone may want
                // to synchronize in its dtor (e.g. lambda closure).
                context->ResetPayload();
                context->pending_final_state_ = Task::State::kCancelled;
            } else {
                try {
                    context->payload_->Perform();
                    // We store an exception in the context to be able to handle
                    // Awaitable::GetErrorResult() even when the owning
                    // task is destroyed (and payload_ is reset to nullptr).
                    context->exception_ = context->payload_->GetException();
                    context->pending_final_state_ = Task::State::kCompleted;
                } catch (const CoroUnwinder&) {
                    context->pending_final_state_ = Task::State::kCancelled;
                } catch (...) {
                    AbortWithCurrentException("A task threw an unsupported exception not derived from std::exception");
                }
            }
        }

        context->task_pipe_ = nullptr;
    }
}

void TaskContext::SetCancelDeadline(Deadline deadline) {
    UASSERT(IsCurrent());
    UASSERT(state_ == Task::State::kRunning);
    cancel_deadline_ = deadline;
    ArmCancellationTimer();
}

bool TaskContext::HasLocalStorage() const noexcept { return local_storage_.has_value(); }

task_local::Storage& TaskContext::GetLocalStorage() noexcept {
    UASSERT(local_storage_);
    return *local_storage_;
}

bool TaskContext::IsReady() const noexcept { return IsFinished(); }

void TaskContext::TryAppendAwaiter(AwaiterPtr& awaiter, std::uintptr_t context) {
    if (awaiter.get() == static_cast<Awaiter*>(this)) {
        ReportDeadlock();
    }
    finish_awaiters_->GetSignalOrAppend(awaiter, context);
}

AwaiterPtr TaskContext::RemoveAwaiter(Awaiter& awaiter, std::uintptr_t context) noexcept {
    return finish_awaiters_->Remove(awaiter, context);
}

std::exception_ptr TaskContext::GetErrorResult() const noexcept {
    UASSERT(IsFinished());
    if (state_.load(std::memory_order_acquire) != Task::State::kCompleted) {
        return std::make_exception_ptr(TaskCancelledException(CancellationReason()));
    }
    if (exception_) {
        return exception_;
    }
    return {};
}

std::size_t TaskContext::DecrementFetchSharedTaskUsages() noexcept { return --shared_task_usages_; }

std::size_t TaskContext::IncrementFetchSharedTaskUsages() noexcept { return ++shared_task_usages_; }

TaskContext::WakeupSource TaskContext::GetPrimaryWakeupSource(SleepState::Flags sleep_flags) {
    static constexpr std::pair<SleepState::Flags, WakeupSource> l[] = {
        {SleepFlags::kWakeupByWaitList, WakeupSource::kNotify},
        {SleepFlags::kWakeupByDeadlineTimer, WakeupSource::kDeadlineTimer},
        {SleepFlags::kWakeupByBootstrap, WakeupSource::kBootstrap},
    };
    for (auto it : l) {
        if (sleep_flags & it.first) {
            return it.second;
        }
    }

    if ((sleep_flags & SleepFlags::kWakeupByCancelRequest) && !(sleep_flags & SleepFlags::kNonCancellable)) {
        return WakeupSource::kCancelRequest;
    }

    UINVARIANT(false, fmt::format("Cannot find valid wakeup source for {}", sleep_flags.GetValue()));
}

bool TaskContext::WasStartedAsCritical() const noexcept { return is_critical_; }

void TaskContext::ResetPayload() noexcept {
    if (!payload_) {
        return;
    }

    std::destroy_at(std::exchange(payload_, nullptr));
}

CountedCoroutinePtr& TaskContext::GetCoroutinePtr() noexcept { return coro_; }

utils::StringLiteral TaskContext::GetActorType() const { return "Task"; }

bool HasWaitSucceeded(TaskContext::WakeupSource wakeup_source) noexcept {
    // Typical synchronization primitives sleep in a WaitList until woken up
    // (which is counted as a success), or they can sometimes wake themselves up
    // using kNotify.
    switch (wakeup_source) {
        case TaskContext::WakeupSource::kNotify:
            return true;
        case TaskContext::WakeupSource::kDeadlineTimer:
        case TaskContext::WakeupSource::kCancelRequest:
            return false;
        case TaskContext::WakeupSource::kNone:
        case TaskContext::WakeupSource::kBootstrap:
            UASSERT(false);
    }

    // Assume that bugs with an unexpected WakeupSource don't reach production.
    return false;
}

}  // namespace impl
}  // namespace engine

#include "cxxabi_eh_globals.inc"

USERVER_NAMESPACE_END
