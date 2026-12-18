#pragma once

USERVER_NAMESPACE_BEGIN

namespace engine::impl {

class TaskContext;

/// @brief Allows the current worker to run a task scheduled by the current task in this scope
/// as soon as the current task segment ends, if the scheduled task belongs to this processor and can run on this
/// thread. The scope stays active across waits, including when the current task resumes on another worker.
/// The scope is active only in a userver coroutine whose task processor enables `enable-handoff-scope`.
///
/// Tasks marked as background (for example, by @ref engine::Yield) go through the regular queue.
/// If several eligible tasks are scheduled before the worker can run them, the newest
/// takes precedence and the previous one goes into the regular queue. After
/// `completion-handoff-max-streak` consecutive handoffs, the worker queues the next
/// candidate and takes a task from the regular queue. A zero limit disables all handoffs.
///
/// @warning After scheduling a task for handoff, the current task should soon suspend or finish.
/// Other workers cannot steal a task pending handoff, so a long-running segment
/// increases that task's scheduling latency.
class HandoffScope final {
public:
    HandoffScope() noexcept;
    HandoffScope(const HandoffScope&) = delete;
    HandoffScope& operator=(const HandoffScope&) = delete;
    ~HandoffScope();

private:
    TaskContext* const context_;
    const bool was_handoff_allowed_;
};

}  // namespace engine::impl

USERVER_NAMESPACE_END
