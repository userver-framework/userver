#include <engine/task/task_queue.hpp>

#include <engine/ev/thread.hpp>
#include <engine/task/task_context.hpp>
#include <userver/compiler/impl/tls.hpp>
#include <userver/utils/assert.hpp>

USERVER_NAMESPACE_BEGIN

namespace engine {

namespace {

constexpr std::size_t kSemaphoreInitialCount = 0;

constinit thread_local TaskQueue::WorkerState worker_state_storage{};

}  // namespace

TaskQueue::TaskQueue(const TaskProcessorConfig& config)
    : queue_semaphore_(kSemaphoreInitialCount, config.spinning_iterations),
      producer_tokens_(config.worker_threads, queue_),
      consumer_tokens_(config.worker_threads, *ev_inbox_, *external_inbox_, queue_)
{
    for (const auto& producer_token : producer_tokens_) {
        UINVARIANT(producer_token.valid(), "Failed to allocate a producer sub-queue for a task processor worker");
    }
}

void TaskQueue::Push(boost::intrusive_ptr<impl::TaskContext>&& context) {
    UASSERT(context);
    DoPush(context.get());
    context.detach();
}

boost::intrusive_ptr<impl::TaskContext> TaskQueue::PopBlocking() {
    // Current thread handles only a single TaskProcessor, see PrepareWorker.
    auto& worker_state = worker_state_storage;
    UASSERT(worker_state.queue == this);

    boost::intrusive_ptr<impl::TaskContext> context{
        DoPopBlocking(worker_state),
        /* add_ref= */ false
    };

    if (!context) {
        // return "stop" token back
        // It goes to this worker's own sub-queue, and the other workers find it there by stealing: no tasks are left.
        DoPush(nullptr);
    }

    return context;
}

void TaskQueue::StopProcessing() { DoPush(nullptr); }

// The permits that the workers have not taken yet.
std::size_t TaskQueue::GetSizeApproximate() const noexcept { return queue_semaphore_.availableApprox(); }

void TaskQueue::PrepareWorker(std::size_t worker_index) {
    UASSERT(worker_index < producer_tokens_.size());
    worker_state_storage = {.queue = this, .worker_index = worker_index};
}

void TaskQueue::DoPush(impl::TaskContext* context) {
    // A publishing coroutine may resume on another worker. Reacquire the TLS state that owns its producer token.
    const WorkerState& worker_state = compiler::impl::GetThreadLocal([]() noexcept -> auto& {
        return worker_state_storage;
    });
    bool enqueued = false;
    if (worker_state.queue == this) {
        enqueued = queue_.enqueue(producer_tokens_[worker_state.worker_index], context);
    } else if (ev::IsEvThread()) {
        enqueued = ev_inbox_->enqueue(context);
    } else {
        enqueued = external_inbox_->enqueue(context);
    }
    // A permit without a task would make a worker look for that task forever.
    UINVARIANT(enqueued, "Failed to enqueue a task to the task queue");
    queue_semaphore_.signal();
}

impl::TaskContext* TaskQueue::DoPopBlocking(WorkerState& worker_state) {
    queue_semaphore_.wait();

    constexpr std::size_t kPopPeriod = 9;
    constexpr std::size_t kRemoteFirstPhase = 0;
    const bool remote_first = worker_state.phase == kRemoteFirstPhase;
    worker_state.phase = (worker_state.phase + 1) % kPopPeriod;

    impl::TaskContext* context{};
    while (true) {
        if (remote_first && TryPopRemote(worker_state, context)) {
            return context;
        }

        if (TryPopLocal(worker_state, context)) {
            return context;
        }

        if (!remote_first && TryPopRemote(worker_state, context)) {
            return context;
        }

        if (TrySteal(worker_state, context)) {
            return context;
        }
    }
}

bool TaskQueue::TryPopLocal(const WorkerState& worker_state, impl::TaskContext*& context) {
    return queue_.try_dequeue_from_producer(producer_tokens_[worker_state.worker_index], context);
}

bool TaskQueue::TryPopRemote(WorkerState& worker_state, impl::TaskContext*& context) {
    ConsumerTokens& consumer_tokens = *consumer_tokens_[worker_state.worker_index];

    constexpr std::size_t kEvInboxFirstRemotePhase = 0;
    const bool ev_inbox_first = worker_state.remote_phase == kEvInboxFirstRemotePhase;
    worker_state.remote_phase = (worker_state.remote_phase + 1) % 2;

    if (ev_inbox_first && ev_inbox_->try_dequeue(consumer_tokens.ev_inbox_token, context)) {
        return true;
    }

    if (external_inbox_->try_dequeue(consumer_tokens.external_inbox_token, context)) {
        return true;
    }

    if (!ev_inbox_first && ev_inbox_->try_dequeue(consumer_tokens.ev_inbox_token, context)) {
        return true;
    }

    return false;
}

bool TaskQueue::TrySteal(const WorkerState& worker_state, impl::TaskContext*& context) {
    return queue_.try_dequeue(consumer_tokens_[worker_state.worker_index]->steal_token, context);
}

}  // namespace engine

USERVER_NAMESPACE_END
