#pragma once

#include <cstddef>
#include <cstdint>

#include <userver/engine/task/current_task.hpp>
#include <userver/engine/task/task_processor_fwd.hpp>
#include <userver/utils/assert.hpp>

USERVER_NAMESPACE_BEGIN

namespace engine::impl {

class TaskContext;

struct WorkerHandoffState final {
    const TaskProcessor* processor{nullptr};
    std::size_t worker_thread_index{};
    // Owns one intrusive reference when non-null. Storing an intrusive_ptr here would make the compiler
    // emit a TLS initialization guard to register its non-trivial destructor.
    TaskContext* lifo_slot{nullptr};
    std::uint32_t streak{0};
    bool is_handoff_allowed_for_worker{false};
};

// A coroutine may resume on another worker. Use compiler::impl::GetThreadLocal in code reachable from coroutines
// so the compiler cannot reuse the previous worker's TLS address.
extern constinit thread_local WorkerHandoffState worker_handoff_state;

// Transfers the slot's intrusive reference to the caller.
[[nodiscard, gnu::always_inline]] inline TaskContext* TryTakeHandoffTask() noexcept {
    auto* const context = worker_handoff_state.lifo_slot;
    if (context) {
        worker_handoff_state.lifo_slot = nullptr;
        ++worker_handoff_state.streak;
    }
    return context;
}

// Only for notifications on the worker stack. A coroutine must use HandoffScope instead.
class [[nodiscard]] WorkerHandoffScope final {
public:
    WorkerHandoffScope() noexcept { AllowHandoffForWorker(); }
    WorkerHandoffScope(const WorkerHandoffScope&) = delete;
    WorkerHandoffScope(WorkerHandoffScope&&) = delete;
    WorkerHandoffScope& operator=(const WorkerHandoffScope&) = delete;
    WorkerHandoffScope& operator=(WorkerHandoffScope&&) = delete;
    ~WorkerHandoffScope() { ResetHandoffForWorker(); }

private:
    static void AllowHandoffForWorker() noexcept {
        UASSERT(worker_handoff_state.processor);
        UASSERT(!current_task::impl::GetRawCurrentTaskContext());
        UASSERT(!worker_handoff_state.is_handoff_allowed_for_worker);
        worker_handoff_state.is_handoff_allowed_for_worker = true;
    }

    static void ResetHandoffForWorker() noexcept {
        UASSERT(worker_handoff_state.is_handoff_allowed_for_worker);
        worker_handoff_state.is_handoff_allowed_for_worker = false;
    }
};

}  // namespace engine::impl

USERVER_NAMESPACE_END
