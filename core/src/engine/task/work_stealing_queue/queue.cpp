#include <engine/task/work_stealing_queue/queue.hpp>

#include <utility>

#include <userver/compiler/impl/tls.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/fixed_array.hpp>

#include <engine/task/task_context.hpp>

USERVER_NAMESPACE_BEGIN

namespace engine::fast {

namespace {

thread_local Worker* local_worker = nullptr;

}  // namespace

Queue::Queue(const TaskProcessorConfig& config)
    : workers_count_(config.worker_threads),
      coordinator_(config.worker_threads),
      workers_(utils::GenerateFixedArray(
          workers_count_,
          [this](std::size_t index) { return Worker{*this, coordinator_, index, workers_count_}; }
      ))
{}

void Queue::PrepareWorker(const std::size_t index) noexcept {
    UINVARIANT(index < workers_count_, "index must be less than workers count");
    local_worker = &workers_[index];
}

Worker* Queue::GetLocalWorker() noexcept {
    return compiler::impl::GetThreadLocal([]() noexcept -> auto& { return local_worker; });
}

void Queue::Push(boost::intrusive_ptr<impl::TaskContext>&& context) {
    UASSERT(context);
    Worker* const worker = GetLocalWorker();
    const bool is_local = (worker != nullptr) && (worker->GetOwner() == this);

    // An external producer may resume the processor's last task. Keep its task counter token
    // alive until notification completes. TaskProcessor joins its own workers before destruction.
    const auto keep_alive = is_local ? nullptr : context->AcquireReferenceForScheduling();
    if (is_local && !context->IsBackground()) {
        worker->Push(context.get());
        context.detach();
    } else {
        global_queue_.Push(std::move(context));
    }

    coordinator_.NotifyNewTask();
}

boost::intrusive_ptr<impl::TaskContext> Queue::PopBlocking() {
    Worker* const worker = GetLocalWorker();
    UASSERT(worker != nullptr);

    impl::TaskContext* const context = worker->PopBlocking();

    return boost::intrusive_ptr<impl::TaskContext>{context, /* add_ref= */ false};
}

void Queue::StopProcessing() noexcept { coordinator_.RequestStop(); }

std::size_t Queue::GetSizeApproximate() const noexcept {
    std::size_t size = global_queue_.GetSize();
    for (const Worker& worker : workers_) {
        size += worker.GetLocalQueueSize();
    }
    return size;
}

}  // namespace engine::fast

USERVER_NAMESPACE_END
