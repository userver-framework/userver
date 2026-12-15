#pragma once

#include <cstddef>

#include <moodycamel/concurrentqueue.h>
#include <moodycamel/lightweightsemaphore.h>
#include <boost/smart_ptr/intrusive_ptr.hpp>

#include <engine/task/task_processor_config.hpp>
#include <userver/concurrent/impl/interference_shield.hpp>
#include <userver/utils/fixed_array.hpp>

USERVER_NAMESPACE_BEGIN

namespace engine {

namespace impl {
class TaskContext;
}  // namespace impl

class TaskQueue final {
public:
    struct WorkerState {
        const TaskQueue* queue{nullptr};
        std::size_t worker_index{0};
        std::size_t phase{0};
        std::size_t remote_phase{0};
    };

    explicit TaskQueue(const TaskProcessorConfig& config);

    void PrepareTaskForFirstRun(impl::TaskContext&) noexcept {}

    void Push(boost::intrusive_ptr<impl::TaskContext>&& context);

    // Returns nullptr as a stop signal
    boost::intrusive_ptr<impl::TaskContext> PopBlocking();

    void StopProcessing();

    std::size_t GetSizeApproximate() const noexcept;

    void PrepareWorker(std::size_t worker_index);

private:
    using Queue = moodycamel::ConcurrentQueue<impl::TaskContext*>;

    struct ConsumerTokens final {
        ConsumerTokens(Queue& ev_inbox, Queue& external_inbox, Queue& queue)
            : ev_inbox_token(ev_inbox),
              external_inbox_token(external_inbox),
              steal_token(queue)
        {}

        moodycamel::ConsumerToken ev_inbox_token;
        moodycamel::ConsumerToken external_inbox_token;
        moodycamel::ConsumerToken steal_token;
    };

    void DoPush(impl::TaskContext* context);

    impl::TaskContext* DoPopBlocking(WorkerState& worker_state);

    bool TryPopLocal(const WorkerState& worker_state, impl::TaskContext*& context);

    bool TryPopRemote(WorkerState& worker_state, impl::TaskContext*& context);

    bool TrySteal(const WorkerState& worker_state, impl::TaskContext*& context);

    // One permit per queued task.
    moodycamel::LightweightSemaphore queue_semaphore_;
    Queue queue_;
    concurrent::impl::InterferenceShield<Queue> ev_inbox_;
    concurrent::impl::InterferenceShield<Queue> external_inbox_;
    utils::FixedArray<moodycamel::ProducerToken> producer_tokens_;
    utils::FixedArray<concurrent::impl::InterferenceShield<ConsumerTokens>> consumer_tokens_;
};

}  // namespace engine

USERVER_NAMESPACE_END
