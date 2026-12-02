#include "task_processor.hpp"

#include <sys/types.h>
#include <csignal>
#include <cstdint>
#include <exception>
#include <latch>
#include <utility>

#if __has_include(<util/system/progname.h>)
#define ARCADIA
#include <util/system/info.h>
#include <util/system/progname.h>
#endif

#include <fmt/format.h>
#include <boost/exception/diagnostic_information.hpp>

#include <userver/compiler/impl/tls.hpp>
#include <userver/compiler/impl/tsan.hpp>
#include <userver/logging/log.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/fast_scope_guard.hpp>
#include <userver/utils/impl/static_registration.hpp>
#include <userver/utils/numeric_cast.hpp>
#include <userver/utils/rand.hpp>
#include <userver/utils/str_icase.hpp>
#include <userver/utils/thread_name.hpp>
#include <userver/utils/threads.hpp>
#include <utils/statistics/thread_statistics.hpp>

#include <engine/task/counted_coroutine_ptr.hpp>
#include <engine/task/task_context.hpp>
#include <engine/task/task_processor_pools.hpp>

USERVER_NAMESPACE_BEGIN

namespace engine {

namespace impl {

struct WorkerHandoffState final {
    bool IsHandoffAllowed() const noexcept {
        if (is_handoff_allowed_for_current_step) {
            return true;
        }
        const auto* current = current_task::GetCurrentTaskContextUnchecked();
        return current && current->IsHandoffAllowed();
    }

    bool CanBypassQueue(const TaskContext& context) const noexcept {
        UASSERT(worker_thread_index != TaskContext::kUnsetThreadIndex);
        if (context.IsBackground()) {
            return false;
        }
        const auto task_thread_index = context.GetThreadPinning();
        return task_thread_index == TaskContext::kUnsetThreadIndex || task_thread_index == worker_thread_index;
    }

    const TaskProcessor* processor{nullptr};
    std::size_t worker_thread_index{TaskContext::kUnsetThreadIndex};
    // Owns one intrusive reference when non-null. Storing an intrusive_ptr here would make the compiler
    // emit a TLS initialization guard to register its non-trivial destructor.
    TaskContext* lifo_slot{nullptr};
    // Completion notifications and wakeups during suspension run on the worker stack.
    bool is_handoff_allowed_for_current_step{false};
};

}  // namespace impl

namespace {

// A coroutine may resume on another worker. Use compiler::impl::GetThreadLocal in code reachable from coroutines
// so the compiler cannot reuse the previous worker's TLS address.
constinit thread_local impl::WorkerHandoffState worker_handoff_state;

[[nodiscard]] auto ResetHandoffPermissionOnScopeExit() noexcept {
    return utils::FastScopeGuard{[]() noexcept { worker_handoff_state.is_handoff_allowed_for_current_step = false; }};
}

template <class Value>
struct OverloadActionAndValue final {
    TaskProcessorSettingsOverloadAction action;
    Value value;
};

template <class OverloadBitAndValue>
constexpr OverloadActionAndValue<OverloadBitAndValue> GetOverloadActionAndValue(
    const std::atomic<OverloadBitAndValue>& x
) noexcept {
    const auto value = x.load();
    if (value < OverloadBitAndValue{0}) {
        return {.action = TaskProcessorSettingsOverloadAction::kIgnore, .value = -value};
    } else {
        return {.action = TaskProcessorSettingsOverloadAction::kCancel, .value = value};
    }
}

bool ShouldSampleQueueLength(std::size_t worker_threads) noexcept {
    constexpr std::size_t kSamplingIntervalPerWorker = 2;
    try {
        return utils::RandRange(kSamplingIntervalPerWorker * worker_threads) == 0;
    } catch (const std::exception&) {
        // If the thread-local RNG fails to initialize, check the queue size directly.
        return true;
    }
}

void SetTaskQueueWaitTimepoint(impl::TaskContext& context) noexcept {
    static constexpr std::size_t kTaskTimestampInterval = 4;
    thread_local std::size_t task_count = 0;
    if (task_count++ == kTaskTimestampInterval) {
        task_count = 0;
        context.SetQueueWaitTimepoint(std::chrono::steady_clock::now());
    } else {
        /* Don't call clock_gettime() too often.
         * This leads to killing some innocent tasks on overload, up to
         * +(kTaskTimestampInterval-1), we may sacrifice them.
         */
        context.SetQueueWaitTimepoint(std::chrono::steady_clock::time_point());
    }
}

// Hooks are modified only before task processors created and only in main
// thread, so it doesn't need any synchronization.
std::vector<std::function<void()>>& ThreadStartedHooks() {
    static std::vector<std::function<void()>> thread_started_hooks;
    return thread_started_hooks;
}

void EmitMagicNanosleep() {
    // If we're ptrace'd (e.g. by strace), the magic syscall tells a tracer
    // that all startup stuff of the current thread is done.
    // Before this timepoint we could do blocking syscalls.
    // From now on, every blocking syscall is a bug.
    const struct timespec ts = {.tv_sec = 0, .tv_nsec = 42};
    nanosleep(&ts, nullptr);
}

void TaskProcessorThreadStartedHook() {
    utils::impl::AssertStaticRegistrationFinished();

    {
        // The block initializes static/global variables by preheating some in-memory caches.
        // Subsequent calls should not access filesystem at all.

        // uses /dev/urandom
        utils::WithDefaultRandom([](auto&) {});

        // uses /dev/urandom
        const utils::StrCaseHash hash;

#ifdef ARCADIA
        // caches result in static variables on the first call
        (void)GetProgramName();
        (void)NSystemInfo::CachedNumberOfCpus();
#endif
    }

    for (const auto& func : ThreadStartedHooks()) {
        func();
    }
    EmitMagicNanosleep();
}

auto MakeTaskQueue(TaskProcessorConfig config) {
#if USERVER_IMPL_HAS_TSAN
    if (config.task_processor_queue != TaskQueueType::kTSanTaskQueue) {
        LOG_WARNING() << "Forcing task processor queue to TaskQueueType::kTSanTaskQueue because of Thread Sanitizer";
        config.task_processor_queue = TaskQueueType::kTSanTaskQueue;
    }
#endif
    using TaskQueueVariant = TaskProcessor::TaskQueueVariant;
    switch (config.task_processor_queue) {
        case TaskQueueType::kGlobalTaskQueue:
            return TaskQueueVariant{std::in_place_type<TaskQueue>, std::move(config)};
        case TaskQueueType::kWorkStealingTaskQueue:
            return TaskQueueVariant{std::in_place_type<fast::Queue>, std::move(config)};
        case TaskQueueType::kPullPinTaskQueue:
            return TaskQueueVariant{std::in_place_type<TaskQueuePullPin>, std::move(config)};
        case TaskQueueType::kTSanTaskQueue:
            return TaskQueueVariant{std::in_place_type<TaskQueueTSan>, std::move(config)};
    }
    UINVARIANT(false, "Unexpected value of TaskQueueType enum");
}

}  // namespace

TaskProcessor::TaskProcessor(TaskProcessorConfig config, std::shared_ptr<impl::TaskProcessorPools> pools)
    : task_queue_(MakeTaskQueue(config)),
      task_counter_(config.worker_threads),
      config_(config),
      plugin_manager_(*this, config.worker_threads),
      pools_(std::move(pools)),
      trace_plugin_(config.worker_threads)
{
    utils::impl::FinishStaticRegistration();
    std::latch workers_left{static_cast<std::ptrdiff_t>(config_.worker_threads)};
    try {
        LOG_INFO()
            << "creating task_processor " << Name() << " "
            << "worker_threads=" << config_.worker_threads << " thread_name=" << config_.thread_name;
        workers_.reserve(config_.worker_threads);
        for (std::size_t i = 0; i < config_.worker_threads; ++i) {
            workers_.emplace_back([this, i, &workers_left] {
                PrepareWorkerThread(i);
                workers_left.count_down();
                ProcessTasks();
                FinalizeWorkerThread();
            });
        }

        cpu_stats_storage_ = std::make_unique<utils::statistics::ThreadPoolCpuStatsStorage>(workers_);
        workers_left.wait();
    } catch (...) {
        Cleanup();
        throw;
    }

    if (config_.trace_coroutines) {
        RegisterPlugin(trace_plugin_);
    }
    if (config_.task_trace_max_csw > 0 && !config_.task_trace_logger_name.empty()) {
        RegisterPlugin(trace_state_transition_plugin_);
    }
}

TaskProcessor::~TaskProcessor() {
    UnregisterPlugin(profiler_execution_plugin_);
    UnregisterPlugin(trace_state_transition_plugin_);
    UnregisterPlugin(trace_plugin_);
    Cleanup();
}

void TaskProcessor::Cleanup() noexcept {
    InitiateShutdown();

    // Some tasks may be bound but not scheduled yet
    task_counter_.WaitForExhaustionBlocking();

    std::visit([](auto&& arg) { return arg.StopProcessing(); }, task_queue_);

    for (auto& w : workers_) {
        w.join();
    }

    UASSERT(!task_counter_.MayHaveTasksAlive());
}

void TaskProcessor::InitiateShutdown() {
    is_shutting_down_ = true;
    detached_contexts_->RequestCancellation(TaskCancellationReason::kShutdown);
}

void TaskProcessor::Schedule(boost::intrusive_ptr<impl::TaskContext>&& context) noexcept {
    UASSERT(context);
    UASSERT(&context->GetTaskProcessor() == this);
    context->MarkQueued();

    if (!TryPutHandoffTask(context)) {
        PushToQueue(std::move(context));
    }
}

void TaskProcessor::AllowHandoffForCurrentStep() noexcept {
    UASSERT(worker_handoff_state.processor == this);
    worker_handoff_state.is_handoff_allowed_for_current_step = true;
}

void TaskProcessor::PushToQueue(boost::intrusive_ptr<impl::TaskContext>&& context) noexcept {
    try {
        SetTaskQueueWaitTimepoint(*context);
        std::visit([&context](auto&& arg) { return arg.Push(std::move(context)); }, task_queue_);
    } catch (...) {
        // We cannot just refuse to run the task because of the lifetime guarantees for tasks and their data.
        utils::AbortWithStacktrace(
            "Unexpected exception from PushToQueue: " + boost::current_exception_diagnostic_information()
        );
    }
}

void TaskProcessor::Adopt(impl::TaskContext& context) { detached_contexts_->Add(context); }

ev::ThreadPool& TaskProcessor::EventThreadPool() { return pools_->EventThreadPool(); }

impl::CountedCoroutinePtr TaskProcessor::GetCoroutine() { return {pools_->GetCoroPool().GetCoroutine(), *this}; }

void TaskProcessor::PrepareTaskForFirstRun(impl::TaskContext& task) noexcept {
    std::visit([&task](auto& queue) { queue.PrepareTaskForFirstRun(task); }, task_queue_);
}

std::size_t TaskProcessor::GetTaskQueueSize() const noexcept {
    return std::visit([](auto&& arg) { return arg.GetSizeApproximate(); }, task_queue_);
}

void TaskProcessor::SetSettings(
    const TaskProcessorSettings& settings,
    const TaskProcessorProfilerSettings& profiler_settings
) {
    sensor_task_queue_wait_time_ = settings.wait_queue_overload.sensor_time_limit_us;

    // We store the overload action and limit in a single atomic, to avoid races
    // on {kIgnore, 10} transitions to {kCancel, 10000}, when the limit is taken
    // from and old value and action from a new one. As a result, with a race
    // we may cancel a task that fits into 10000 limit.
    //
    // see GetOverloadActionAndValue()
    UASSERT(settings.wait_queue_overload.time_limit_us >= std::chrono::microseconds{0});
    static_assert(
        std::is_unsigned_v<decltype(settings.wait_queue_overload.length_limit)>,
        "Could hold negative values, add a runtime check that the "
        "value is positive"
    );
    switch (settings.wait_queue_overload.action) {
        case TaskProcessorSettingsOverloadAction::kCancel:
            action_bit_and_max_task_queue_wait_time_ = settings.wait_queue_overload.time_limit_us;
            action_bit_and_max_task_queue_wait_length_ = utils::numeric_cast<
                std::int64_t>(settings.wait_queue_overload.length_limit);
            break;
        case TaskProcessorSettingsOverloadAction::kIgnore:
            action_bit_and_max_task_queue_wait_time_ = -settings.wait_queue_overload.time_limit_us;
            action_bit_and_max_task_queue_wait_length_ = -utils::numeric_cast<
                std::int64_t>(settings.wait_queue_overload.length_limit);
            break;
    }

    auto threshold = profiler_settings.execution_slice_threshold_us;
    if (!profiler_settings.enabled) {
        threshold = std::chrono::microseconds{0};
    }

    if (threshold.count() > 0) {
        auto old_threshold = task_profiler_threshold_.exchange(threshold);
        if (old_threshold.count() == 0) {
            RegisterPlugin(profiler_execution_plugin_);
            LOG_WARNING() << fmt::format(
                "Task profiling is now enabled for task processor '{}' "
                "(threshold={}us), you may "
                "change settings or disable it in "
                "USERVER_TASK_PROCESSOR_PROFILER_DEBUG config",
                config_.thread_name,
                threshold.count()
            );
        }
    } else {
        auto old_threshold = task_profiler_threshold_.exchange(std::chrono::microseconds(0));
        if (old_threshold.count() > 0) {
            UnregisterPlugin(profiler_execution_plugin_);
            LOG_WARNING() << fmt::format(
                "Task profiling is now disabled for task processor '{}', you may "
                "enable it in USERVER_TASK_PROCESSOR_PROFILER_DEBUG config",
                config_.thread_name
            );
        }
    }
    profiler_force_stacktrace_.store(profiler_settings.profiler_force_stacktrace.value_or(false));
}

std::chrono::microseconds TaskProcessor::GetProfilerThreshold() const noexcept {
    return task_profiler_threshold_.load();
}

bool TaskProcessor::ShouldProfilerForceStacktrace() const noexcept { return profiler_force_stacktrace_.load(); }

std::size_t TaskProcessor::GetTaskTraceMaxCswForNewTask() const {
    static thread_local std::size_t count = 0;
    if (count++ == config_.task_trace_every) {
        count = 0;
        return config_.task_trace_max_csw;
    } else {
        return 0;
    }
}

const std::string& TaskProcessor::GetTaskTraceLoggerName() const { return config_.task_trace_logger_name; }

void TaskProcessor::SetTaskTraceLogger(logging::LoggerPtr logger) {
    task_trace_logger_ = std::move(logger);
    [[maybe_unused]] const auto
        was_task_trace_logger_set = task_trace_logger_set_.exchange(true, std::memory_order_release);
    UASSERT(!was_task_trace_logger_set);
}

logging::LoggerPtr TaskProcessor::GetTaskTraceLogger() const {
    // logger macros should be ready to deal with null logger
    if (!task_trace_logger_set_.load(std::memory_order_acquire)) {
        return {};
    }
    return task_trace_logger_;
}

std::vector<std::uint8_t> TaskProcessor::CollectCurrentLoadPct() const {
    UASSERT(cpu_stats_storage_);

    return cpu_stats_storage_->CollectCurrentLoadPct();
}

TaskProcessor& TaskProcessor::GetBlockingTaskProcessor() {
    if (fs_task_processor_) {
        return *fs_task_processor_;
    }
    return *this;
}

void TaskProcessor::SetBlockingTaskProcessor(TaskProcessor& task_processor) { fs_task_processor_ = &task_processor; }

std::size_t GetQueueSize(const TaskProcessor& task_processor) noexcept { return task_processor.GetTaskQueueSize(); }

std::size_t GetWorkerCount(const TaskProcessor& task_processor) noexcept { return task_processor.GetWorkerCount(); }

void TaskProcessor::HookBeforeSleep(impl::TaskContext& task) noexcept { plugin_manager_.HookBeforeSleep(task); }

void TaskProcessor::HookAfterWakeup(impl::TaskContext& task) noexcept { plugin_manager_.HookAfterWakeup(task); }

void TaskProcessor::HookTaskStart(impl::TaskContext& task) noexcept { plugin_manager_.HookTaskStart(task); }

void TaskProcessor::HookTaskStop(impl::TaskContext& task) noexcept { plugin_manager_.HookTaskStop(task); }

void TaskProcessor::RegisterPlugin(PluginBase& plugin) { plugin_manager_.RegisterPlugin(plugin); }

void TaskProcessor::UnregisterPlugin(PluginBase& plugin) noexcept { plugin_manager_.UnregisterPlugin(plugin); }

const TracePlugin& TaskProcessor::GetTracePlugin() const { return trace_plugin_; }

void RegisterThreadStartedHook(std::function<void()> func) {
    utils::impl::AssertStaticRegistrationAllowed("Calling engine::RegisterThreadStartedHook()");
    ThreadStartedHooks().push_back(std::move(func));
}

void TaskProcessor::PrepareWorkerThread(std::size_t index) noexcept {
    switch (config_.os_scheduling) {
        case OsScheduling::kNormal:
            break;
        case OsScheduling::kLowPriority:
            utils::SetCurrentThreadLowPriorityScheduling();
            break;
        case OsScheduling::kIdle:
            utils::SetCurrentThreadIdleScheduling();
            break;
    }

    std::visit([index](auto& obj) { obj.PrepareWorker(index); }, task_queue_);

    pools_->GetCoroPool().PrepareLocalCache();

    utils::SetCurrentThreadName(fmt::format("{}_{}", config_.thread_name, index));

    impl::SetLocalTaskCounterData(task_counter_, index);

    worker_handoff_state.processor = this;
    worker_handoff_state.worker_thread_index = index;

    pools_->GetCoroPool().RegisterThread();

    TaskProcessorThreadStartedHook();
}

void TaskProcessor::FinalizeWorkerThread() noexcept {
    UASSERT(!worker_handoff_state.lifo_slot);
    worker_handoff_state.processor = nullptr;
    worker_handoff_state.worker_thread_index = impl::TaskContext::kUnsetThreadIndex;

    pools_->GetCoroPool().ClearLocalCache();
}

void TaskProcessor::ProcessTasks() noexcept {
    std::uint32_t handoff_streak = 0;

    while (true) {
        auto context = TryTakeHandoffTask(handoff_streak);
        if (!context) {
            context = std::visit([](auto&& arg) { return arg.PopBlocking(); }, task_queue_);
            if (!context) {
                break;
            }
        }

        CheckShutdown(*context);
        // Measure the wait time before checking the queue length, which may take a lock.
        CheckWaitTime(*context);
        CheckQueueLength(*context);

        {
            // Passing a separate intrusive_ptr by reference to DoStep helps alias analysis prove that
            // `context` is still empty when assigning the result of PopBlocking(), avoiding a redundant null check.
            auto step_context = std::move(context);
            const impl::TaskCounter::RunningToken token{GetTaskCounter()};
            const auto reset_handoff_permission = ResetHandoffPermissionOnScopeExit();
            step_context->DoStep(std::move(step_context));
        }

        pools_->GetCoroPool().AccountStackUsage();
    }
}

bool TaskProcessor::TryPutHandoffTask(boost::intrusive_ptr<impl::TaskContext>& context) noexcept {
    if (config_.completion_handoff_max_streak == 0) {
        return false;
    }

    auto& handoff_state = compiler::impl::GetThreadLocal([]() noexcept -> auto& { return worker_handoff_state; });
    if (handoff_state.processor != this || !handoff_state.IsHandoffAllowed() || !handoff_state.CanBypassQueue(*context))
    {
        return false;
    }

    if (auto* const displaced = std::exchange(handoff_state.lifo_slot, context.detach())) {
        boost::intrusive_ptr<impl::TaskContext> push_context{displaced, /*add_ref=*/false};
        PushToQueue(std::move(push_context));
    }
    return true;
}

boost::intrusive_ptr<impl::TaskContext> TaskProcessor::TryTakeHandoffTask(std::uint32_t& handoff_streak) noexcept {
    auto& handoff_state = worker_handoff_state;
    if (!handoff_state.lifo_slot) {
        handoff_streak = 0;
        return {};
    }

    boost::intrusive_ptr<impl::TaskContext> context{std::exchange(handoff_state.lifo_slot, nullptr), /*add_ref=*/false};
    if (handoff_streak < config_.completion_handoff_max_streak) [[likely]] {
        ++handoff_streak;
        context->SetQueueWaitTimepoint({});
        return context;
    }

    handoff_streak = 0;
    PushToQueue(std::move(context));
    return {};
}

void TaskProcessor::CheckShutdown(impl::TaskContext& context) const noexcept {
    if (is_shutting_down_) {
        context.RequestCancel(TaskCancellationReason::kShutdown);
    }
}

void TaskProcessor::CheckWaitTime(impl::TaskContext& context) {
    const auto [action, max_wait_time] = GetOverloadActionAndValue(action_bit_and_max_task_queue_wait_time_);
    const auto sensor_wait_time = sensor_task_queue_wait_time_.load();

    if (max_wait_time.count() == 0 && sensor_wait_time.count() == 0) {
        SetTaskQueueWaitTimeOverloaded(false);
        return;
    }

    static constexpr std::chrono::steady_clock::time_point kNoWaitSample{};
    const auto wait_timepoint = context.GetQueueWaitTimepoint();
    if (wait_timepoint != kNoWaitSample) {
        const auto wait_time = std::chrono::steady_clock::now() - wait_timepoint;

        SetTaskQueueWaitTimeOverloaded(max_wait_time.count() && wait_time >= max_wait_time);

        if (sensor_wait_time.count() && wait_time >= sensor_wait_time) {
            GetTaskCounter().AccountTaskOverloadSensor();
        } else {
            GetTaskCounter().AccountTaskNoOverloadSensor();
        }
    }

    // Direct handoffs and unsampled dequeues reuse the last overload decision.
    // Don't cancel critical tasks, but use their timestamp to cancel other tasks
    if (overloaded_cache_->overloaded_by_wait_time.load()) {
        HandleOverload(context, action);
    }
}

void TaskProcessor::CheckQueueLength(impl::TaskContext& context) noexcept {
    const auto [action, max_queue_length] = GetOverloadActionAndValue(action_bit_and_max_task_queue_wait_length_);
    if (max_queue_length && !context.IsCritical()) {
        UASSERT(max_queue_length > 0);
        if (const auto overload_size = GetOverloadByLength(max_queue_length)) {
            HandleQueueLengthOverload(context, action, overload_size, max_queue_length);
        }
    }
}

void TaskProcessor::SetTaskQueueWaitTimeOverloaded(bool new_value) noexcept {
    auto& atomic = overloaded_cache_->overloaded_by_wait_time;
    // The check helps to reduce contention.
    if (atomic.load(std::memory_order_relaxed) != new_value) {
        atomic.store(new_value, std::memory_order_relaxed);
    }
}

void TaskProcessor::HandleQueueLengthOverload(
    impl::TaskContext& context,
    TaskProcessorSettingsOverloadAction action,
    std::size_t overload_size,
    std::size_t max_queue_length
) noexcept {
    LOG_LIMITED_WARNING()
        << "Task queue overloaded: task_queue_size_approximate=" << overload_size << " "
        << "length_limit=" << max_queue_length << " task_processor=" << Name()
        << ". Make sure that there's enough system resources to process so "
           "many tasks, adjust the "
           "`default-service.default-task-processor.wait_queue_overload."
           "length_limit` parameter in USERVER_TASK_PROCESSOR_QOS dynamic "
           "config to increase the limit.";
    HandleOverload(context, action);
}

void TaskProcessor::HandleOverload(impl::TaskContext& context, TaskProcessorSettingsOverloadAction action) noexcept {
    GetTaskCounter().AccountTaskOverload();

    if (action == TaskProcessorSettingsOverloadAction::kCancel) {
        if (context.IsCritical()) {
            LOG_TRACE()
                << "Task with task_id=" << logging::HexShort(context.GetTaskId())
                << " was waiting in queue for too long, but it is marked "
                   "as critical, not cancelling.";
        } else if (context.RequestCancel(TaskCancellationReason::kOverload)) {
            GetTaskCounter().AccountTaskCancelOverload();
            LOG_LIMITED_WARNING()
                << "Task with task_id=" << logging::HexShort(context.GetTaskId())
                << " was waiting in queue for too long, cancelling. Make sure that "
                   "there's no blocking syscalls in the task, use utils::CpuRelax. "
                   "Adjust the `default-service.default-task-processor."
                   "wait_queue_overload.sensor_time_limit_us` parameter in "
                   "USERVER_TASK_PROCESSOR_QOS dynamic config to increase the limit.";
        }
    }
}

TaskProcessor::OverloadByLength TaskProcessor::GetOverloadByLength(const std::size_t max_queue_length) noexcept {
    const auto old_overload_by_length = overloaded_cache_->overload_by_length.load();
    // While overloaded, recheck every eligible task so cancellations stop as soon as the queue drains.
    if (old_overload_by_length == 0 && !ShouldSampleQueueLength(config_.worker_threads)) {
        return old_overload_by_length;
    }

    // ComputeOverloadByLength requires computing task queue length, which is too expensive to do for every task.
    // So we cache the Overloaded state and only recompute it once in a while.
    return ComputeOverloadByLength(old_overload_by_length, max_queue_length);
}

TaskProcessor::OverloadByLength TaskProcessor::ComputeOverloadByLength(
    const OverloadByLength old_overload_by_length,
    const std::size_t max_queue_length
) noexcept {
    static constexpr std::size_t kExitOverloadStatusFactorNumerator = 19;
    static constexpr std::size_t kExitOverloadStatusFactorDenominator = 20;

    const auto queue_size = GetTaskQueueSize();

    // Avoid rapid entering-exiting "overloaded by length" state with associated
    // contention.
    const auto size_limit =
        old_overload_by_length
            ? kExitOverloadStatusFactorNumerator * max_queue_length / kExitOverloadStatusFactorDenominator
            : max_queue_length;

    const OverloadByLength new_overload_by_length = queue_size >= size_limit ? queue_size : 0;

    if (new_overload_by_length != old_overload_by_length) {
        overloaded_cache_->overload_by_length.store(new_overload_by_length, std::memory_order_relaxed);
    }
    return new_overload_by_length;
}

}  // namespace engine

USERVER_NAMESPACE_END
