#include <engine/task/task_queue.hpp>

#include <optional>

#include <engine/task/task_context.hpp>
#include <engine/task/worker_handoff_scope.hpp>

USERVER_NAMESPACE_BEGIN

namespace engine {

namespace {

constexpr std::size_t kSemaphoreInitialCount = 0;

constinit thread_local std::optional<moodycamel::ConsumerToken> consumer_token;

}  // namespace

TaskQueue::TaskQueue(const TaskProcessorConfig& config)
    : queue_semaphore_(kSemaphoreInitialCount, config.spinning_iterations)
{}

void TaskQueue::Push(boost::intrusive_ptr<impl::TaskContext>&& context) {
    UASSERT(context);
    DoPush(context.get());
    context.detach();
}

boost::intrusive_ptr<impl::TaskContext> TaskQueue::PopBlocking() {
    if (auto* const next = impl::TryTakeHandoffTask()) {
        return {next, /*add_ref=*/false};
    }

    queue_semaphore_.wait();
    return PopAfterWait(consumer_token.value());
}

void TaskQueue::StopProcessing() { DoPush(nullptr); }

std::size_t TaskQueue::GetSizeApproximate() const noexcept { return queue_.size_approx(); }

void TaskQueue::PrepareWorker(std::size_t) { consumer_token.emplace(queue_); }

void TaskQueue::DoPush(impl::TaskContext* context) {
    // This piece of code is copy-pasted from
    // moodycamel::BlockingConcurrentQueue::enqueue
    queue_.enqueue(context);
    queue_semaphore_.signal();
}

boost::intrusive_ptr<impl::TaskContext> TaskQueue::PopAfterWait(moodycamel::ConsumerToken& token) {
    impl::TaskContext* context{};

    while (!queue_.try_dequeue(token, context)) {
        // Can happen when another consumer steals our item in exchange for another
        // item in a Moodycamel sub-queue that we have already passed.
    }

    if (!context) {
        // Return the stop token for the other workers.
        DoPush(nullptr);
    }
    return {context, /*add_ref=*/false};
}

}  // namespace engine

USERVER_NAMESPACE_END
