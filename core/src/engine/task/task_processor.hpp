#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <thread>
#include <variant>
#include <vector>

#include <boost/smart_ptr/intrusive_ptr.hpp>

#include <engine/plugin_manager.hpp>
#include <engine/profiler_execution_plugin.hpp>
#include <engine/task/task_counter.hpp>
#include <engine/task/task_processor_config.hpp>
#include <engine/task/task_queue.hpp>
#include <engine/task/task_queue_pull_pin.hpp>
#include <engine/task/task_queue_tsan.hpp>
#include <engine/task/work_stealing_queue/queue.hpp>
#include <engine/trace_state_transition_plugin.hpp>
#include <engine/tracer_plugin.hpp>
#include <userver/concurrent/impl/interference_shield.hpp>
#include <userver/engine/impl/detached_tasks_sync_block.hpp>
#include <userver/logging/logger.hpp>
#include <utils/statistics/thread_statistics.hpp>

#include <dynamic_config/variables/USERVER_TASK_PROCESSOR_PROFILER_DEBUG.hpp>

USERVER_NAMESPACE_BEGIN

namespace engine {

namespace impl {
class TaskContext;
class TaskProcessorPools;
class CountedCoroutinePtr;
}  // namespace impl

namespace ev {
class ThreadPool;
}  // namespace ev

class TaskProcessor final {
public:
    using TaskQueueVariant = std::variant<TaskQueue, fast::Queue, TaskQueuePullPin, TaskQueueTSan>;

    TaskProcessor(TaskProcessorConfig, std::shared_ptr<impl::TaskProcessorPools>);
    ~TaskProcessor();

    void InitiateShutdown();

    void Schedule(boost::intrusive_ptr<impl::TaskContext>&&) noexcept;

    // Called only on the worker stack.
    void AllowHandoffForCurrentStep() noexcept;

    bool IsHandoffScopeEnabled() const noexcept { return config_.enable_handoff_scope; }

    void Adopt(impl::TaskContext& context);

    impl::CountedCoroutinePtr GetCoroutine();

    // Called once on the worker stack, before entering the coroutine for this task.
    void PrepareTaskForFirstRun(impl::TaskContext& task) noexcept;

    ev::ThreadPool& EventThreadPool();

    std::shared_ptr<impl::TaskProcessorPools> GetTaskProcessorPools() { return pools_; }

    impl::TaskProcessorPools& GetTaskProcessorPoolsRef() { return *pools_; }

    const std::string& Name() const noexcept { return config_.name; }

    impl::TaskCounter& GetTaskCounter() noexcept { return task_counter_; }

    const impl::TaskCounter& GetTaskCounter() const { return task_counter_; }

    std::size_t GetTaskQueueSize() const noexcept;

    std::size_t GetWorkerCount() const noexcept { return workers_.size(); }

    void SetSettings(const TaskProcessorSettings& settings, const TaskProcessorProfilerSettings& profiler_settings);

    std::chrono::microseconds GetProfilerThreshold() const noexcept;

    bool ShouldProfilerForceStacktrace() const noexcept;

    std::size_t GetTaskTraceMaxCswForNewTask() const;

    const std::string& GetTaskTraceLoggerName() const;

    void SetTaskTraceLogger(logging::LoggerPtr logger);

    logging::LoggerPtr GetTaskTraceLogger() const;

    std::vector<std::uint8_t> CollectCurrentLoadPct() const;

    TaskProcessor& GetBlockingTaskProcessor();

    void SetBlockingTaskProcessor(TaskProcessor& task_processor);

    void HookBeforeSleep(impl::TaskContext& task) noexcept;

    void HookAfterWakeup(impl::TaskContext& task) noexcept;

    void HookTaskStart(impl::TaskContext& task) noexcept;

    void HookTaskStop(impl::TaskContext& task) noexcept;

    void RegisterPlugin(PluginBase& plugin);

    void UnregisterPlugin(PluginBase& plugin) noexcept;

    const TracePlugin& GetTracePlugin() const;

private:
    // Contains queue size cache when overloaded by length, 0 otherwise.
    using OverloadByLength = std::size_t;

    struct OverloadedCache final {
        std::atomic<bool> overloaded_by_wait_time{false};
        std::atomic<OverloadByLength> overload_by_length{0};
    };

    void Cleanup() noexcept;

    void PrepareWorkerThread(std::size_t index) noexcept;

    void FinalizeWorkerThread() noexcept;

    void ProcessTasks() noexcept;

    [[gnu::always_inline]]
    inline bool TryPutHandoffTask(boost::intrusive_ptr<impl::TaskContext>& context) noexcept;

    [[gnu::always_inline]]
    static inline boost::intrusive_ptr<impl::TaskContext> TryTakeHandoffTask() noexcept;

    void PushToQueue(boost::intrusive_ptr<impl::TaskContext>&& context) noexcept;

    void CheckShutdown(impl::TaskContext& context) const noexcept;

    void CheckWaitTime(impl::TaskContext& context);

    void CheckQueueLength(impl::TaskContext& context) noexcept;

    void SetTaskQueueWaitTimeOverloaded(bool new_value) noexcept;

    [[gnu::cold]] void HandleQueueLengthOverload(
        impl::TaskContext& context,
        TaskProcessorSettingsOverloadAction action,
        std::size_t overload_size,
        std::size_t max_queue_length
    ) noexcept;

    void HandleOverload(impl::TaskContext& context, TaskProcessorSettingsOverloadAction) noexcept;

    OverloadByLength GetOverloadByLength(std::size_t max_queue_length) noexcept;

    OverloadByLength ComputeOverloadByLength(OverloadByLength old_overload_by_length, std::size_t max_queue_length)
        noexcept;

    concurrent::impl::InterferenceShield<impl::DetachedTasksSyncBlock> detached_contexts_{
        impl::DetachedTasksSyncBlock::StopMode::kCancel
    };
    concurrent::impl::InterferenceShield<OverloadedCache> overloaded_cache_;
    TaskQueueVariant task_queue_;
    impl::TaskCounter task_counter_;

    const TaskProcessorConfig config_;
    PluginManager plugin_manager_;
    const std::shared_ptr<impl::TaskProcessorPools> pools_;
    std::vector<std::thread> workers_;
    logging::LoggerPtr task_trace_logger_{nullptr};

    std::atomic<std::chrono::microseconds> task_profiler_threshold_{{}};
    std::atomic<std::chrono::microseconds> sensor_task_queue_wait_time_{{}};

    std::atomic<std::chrono::microseconds> action_bit_and_max_task_queue_wait_time_{{}};
    std::atomic<std::int64_t> action_bit_and_max_task_queue_wait_length_{0};

    std::atomic<bool> profiler_force_stacktrace_{false};
    std::atomic<bool> is_shutting_down_{false};
    std::atomic<bool> task_trace_logger_set_{false};

    std::unique_ptr<utils::statistics::ThreadPoolCpuStatsStorage> cpu_stats_storage_{nullptr};
    TaskProcessor* fs_task_processor_{nullptr};

    // TracePlugin must start before any task is created to account it.
    TracePlugin trace_plugin_;
    TraceStateTransitionPlugin trace_state_transition_plugin_;
    ProfilerExecutionPlugin profiler_execution_plugin_;
};

/// Register a function that runs on all threads on task processor creation.
/// Used for pre-initializing thread_local variables with heavy constructors
/// (constructor that does blocking system calls, file access, ...):
///
/// @note It is a low-level function. You might not want to use it.
void RegisterThreadStartedHook(std::function<void()>);

}  // namespace engine

USERVER_NAMESPACE_END
