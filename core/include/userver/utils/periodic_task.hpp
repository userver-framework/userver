#pragma once

/// @file userver/utils/periodic_task.hpp
/// @brief @copybrief utils::PeriodicTask

#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include <userver/compiler/impl/lifetime.hpp>
#include <userver/logging/level.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/fast_pimpl.hpp>
#include <userver/utils/flags.hpp>

USERVER_NAMESPACE_BEGIN

namespace engine {
class TaskProcessor;
}  // namespace engine

namespace testsuite {
class PeriodicTaskControl;
class TestsuiteTasks;
}  // namespace testsuite

namespace utils {

class ResourceScopeStorage;

/// @ingroup userver_concurrency
///
/// @brief Task that periodically runs a user callback. Callback is started
/// after the previous callback execution is finished every `period + A - B`,
/// where:
/// * `A` is `+/- distribution * rand(0.0, 1.0)` if Flags::kChaotic flag is set,
///   otherwise is `0`;
/// * `B` is the time of previous callback execution if Flags::kStrong flag is
///   set, otherwise is `0`;
///
/// TaskProcessor to execute the callback and many other options are specified
/// in PeriodicTask::Settings.
class PeriodicTask final {
public:
    enum class Flags {
        /// None of the below flags
        kNone = 0,
        /// Immediately call a function
        kNow = 1 << 0,
        /// Account function call time as a part of wait period
        kStrong = 1 << 1,
        /// Randomize wait period (+-25% by default)
        kChaotic = 1 << 2,
        /// @deprecated Does nothing, PeriodicTask is always spawned as
        /// `engine::Task::Importance::kCritical`.
        /// @note Although this periodic task cannot be cancelled due to
        /// system overload, it's cancelled upon calling `Stop`.
        /// Subtasks that may be spawned in the callback
        /// are not critical by default and may be cancelled as usual.
        kCritical = 1 << 4,
    };

    /// Configuration parameters for PeriodicTask.
    struct Settings final {
        static constexpr uint8_t kDistributionPercent = 25;

        constexpr /*implicit*/ Settings(
            std::chrono::milliseconds period,
            utils::Flags<Flags> flags = {},
            logging::Level span_level = logging::Level::kInfo
        )
            : Settings(period, kDistributionPercent, flags, span_level)
        {}

        constexpr Settings(
            std::chrono::milliseconds period,
            std::chrono::milliseconds distribution,
            utils::Flags<Flags> flags = {},
            logging::Level span_level = logging::Level::kInfo
        )
            : period(period),
              distribution(distribution),
              flags(flags),
              span_level(span_level)
        {
            UASSERT(distribution <= period);
        }

        constexpr Settings(
            std::chrono::milliseconds period,
            uint8_t distribution_percent,
            utils::Flags<Flags> flags = {},
            logging::Level span_level = logging::Level::kInfo
        )
            : Settings(period, period * distribution_percent / 100, flags, span_level)
        {
            UASSERT(distribution_percent <= 100);
        }

        template <class Rep, class Period>
        constexpr /*implicit*/ Settings(std::chrono::duration<Rep, Period> period)
            : Settings(period, kDistributionPercent, {}, logging::Level::kInfo)
        {}

        bool operator==(const Settings& other) const noexcept;

        // Note: Tidy requires us to explicitly initialize these fields, although
        // the initializers are never used.

        /// @brief Period for the task execution. Task is repeated every
        /// `(period +/- distribution) - time of previous execution`
        std::chrono::milliseconds period{};

        /// @brief Jitter for task repetitions. If kChaotic is set in `flags`
        /// the task is repeated every
        /// `(period +/- distribution) - time of previous execution`
        std::chrono::milliseconds distribution{};

        /// @brief Used instead of `period` in case of exception, if set.
        std::optional<std::chrono::milliseconds> exception_period;

        /// @brief Flags that control the behavior of PeriodicTask.
        utils::Flags<Flags> flags{};

        /// @brief tracing::Span that measures each execution of the task
        /// uses this logging level.
        logging::Level span_level{logging::Level::kInfo};

        /// @brief TaskProcessor to execute the task. If nullptr then the
        /// PeriodicTask::Start() calls engine::current_task::GetTaskProcessor()
        /// to get the TaskProcessor.
        engine::TaskProcessor* task_processor{nullptr};
    };

    /// Signature of the task to be executed each period.
    using Callback = std::function<void()>;

    /// Default constructor that does nothing.
    PeriodicTask();

    PeriodicTask(PeriodicTask&&) = delete;
    PeriodicTask(const PeriodicTask&) = delete;

    /// Constructs the periodic task and calls Start()
    /// @see StartPeriodicTask
    PeriodicTask(std::string name, Settings settings, Callback callback);

    /// Stops the periodic execution of previous task and starts the periodic
    /// execution of the new task.
    /// @see StartPeriodicTask
    void Start(std::string name, Settings settings, Callback callback);

    ~PeriodicTask();

    /// @brief Stops the PeriodicTask. If a Step() is in progress, cancels it and
    /// waits for its completion.
    /// @warning PeriodicTask must be stopped before the callback becomes invalid.
    /// E.g. if your class X stores PeriodicTask and the callback is class' X
    /// method, you have to explicitly stop PeriodicTask in ~X() as after ~X()
    /// exits the object is destroyed and using X's 'this' in callback is UB.
    void Stop() noexcept;

    /// Set all settings except flags. All flags must be set at the start.
    void SetSettings(Settings settings);

    /// @brief Non-blocking force next iteration.
    ///
    /// Returns immediately, without waiting for Step() to finish.
    ///
    /// - If PeriodicTask isn't running, then a Step() will be performed at the
    /// start.
    /// - If the PeriodicTask is waiting for the next iteration, then the wait is
    /// interrupted and the next Step() is executed.
    /// - If Step() is being executed, the current iteration will be completed and
    /// only after that a new iteration will be called. Reason: the current
    /// iteration is considered to be using stale data.
    ///
    /// @note If 'ForceStepAsync' is called multiple times while Step() is
    /// being executed, all events will be conflated (one extra Step() call will
    /// be executed).
    void ForceStepAsync();

    /// Force next DoStep() iteration. It is guaranteed that there is at least one
    /// call to DoStep() during SynchronizeDebug() execution. DoStep() is executed
    /// as usual in the PeriodicTask's task (NOT in current task).
    /// @param preserve_span run periodic task current span if true. It's here for
    /// backward compatibility with existing tests. Will be removed in
    /// TAXIDATA-1499.
    /// @returns true if task was successfully executed.
    /// @note On concurrent invocations, the task is guaranteed to be invoked
    /// serially, one time after another.
    bool SynchronizeDebug(bool preserve_span = false);

    /// Skip Step() calls from loop until ResumeDebug() is called. If DoStep()
    /// is executing, wait its completion, for a potentially long time.
    /// The purpose is to control task execution from tests.
    void SuspendDebug();

    /// Stop skipping Step() calls from loop. Returns without waiting for
    /// DoStep() call. The purpose is to control task execution from tests.
    void ResumeDebug();

    /// Checks if a periodic task (not a single iteration only) is running.
    /// It may be in a callback execution or sleeping between callbacks.
    bool IsRunning() const;

    /// Make this periodic task available for testsuite. Testsuite provides a way
    /// to call it directly from testcase.
    void RegisterInTestsuite(USERVER_NAMESPACE::testsuite::PeriodicTaskControl& periodic_task_control);

    /// Get current settings. Note that they might become stale very quickly.
    Settings GetCurrentSettings() const;

    /// @brief Returns the task name, or "<name not set>" before a name is assigned.
    /// The returned view remains valid until this object is destroyed.
    std::string_view GetName() const USERVER_IMPL_LIFETIME_BOUND;

private:
    friend void StartPeriodicTask(
        ResourceScopeStorage& scopes,
        testsuite::TestsuiteTasks& testsuite_tasks,
        PeriodicTask& periodic_task,
        std::string name,
        const Settings& settings,
        Callback callback
    );

    void PrepareScopedStart(std::string name, const Settings& settings);

    void StartPrepared(Callback callback);

    class Impl;
    constexpr static std::size_t kSize = 448;
    constexpr static std::size_t kAlignment = 16;
    utils::FastPimpl<Impl, kSize, kAlignment> impl_;
};

/// Starts PeriodicTask for high-level business tasks.
/// It checks for testsuite and either:
/// - registers the task in testsuite wihtout actual periodic start
///   (in testsuite environment);
/// - actually starts the periodic (otherwise).
///
/// This function makes non-deterministic PeriodicTask testable and predictable.
/// PeriodicTask::Start might lead to unexpected behaviour in tests (especially between the tests) and, as a result, to
/// flaky tests. Use raw PeriodicTask::Start only for low-level maintenance jobs like network keepalive or other
/// housekeeping.
void StartPeriodicTask(
    PeriodicTask& periodic_task,
    std::string name,
    const PeriodicTask::Settings& settings,
    PeriodicTask::Callback callback,
    testsuite::TestsuiteTasks& testsuite_tasks
);

/// @brief Registers a high-level business periodic task for scoped execution in production and manual invocation
/// in testsuite.
///
/// In production, registration during construction defers startup until the owner is fully constructed.
/// Registration on an already-open @ref utils::ResourceScopeStorage starts immediately. Initial settings are applied
/// synchronously. Changes made through @ref utils::PeriodicTask::SetSettings before scope opening are used at startup.
/// Without an explicit task processor, the worker uses the task processor on which the scope opens.
/// Closing the scope cancels and joins the worker. The task and callback dependencies must remain alive until
/// the scope closes. Register each task only once and do not start it manually while the scope owns it.
/// See @ref resource_scopes_parameter "where to obtain scopes".
///
/// In testsuite mode, opening the scope registers the callback as `periodic/<name>` without starting the worker.
/// This makes tests deterministic by letting them decide when to run the callback. Use raw
/// @ref utils::PeriodicTask::Start only for low-level maintenance tasks such as network keepalive or housekeeping.
///
/// In testsuite mode, scope cleanup unregisters the task using @ref testsuite::TestsuiteTasks::UnregisterTask.
/// The registry must outlive the scope. Unregistering does not wait for pending or in-flight invocations;
/// callers must ensure those have finished before destroying the callback's dependencies.
/// @throws std::runtime_error At scope opening if the testsuite task name is already registered.
void StartPeriodicTask(
    ResourceScopeStorage& scopes,
    testsuite::TestsuiteTasks& testsuite_tasks,
    PeriodicTask& periodic_task,
    std::string name,
    const PeriodicTask::Settings& settings,
    PeriodicTask::Callback callback
);

}  // namespace utils

USERVER_NAMESPACE_END
