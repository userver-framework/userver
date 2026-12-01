#include <userver/engine/impl/awaiter.hpp>

#include <engine/task/task_context.hpp>
#include <userver/utils/assert.hpp>

USERVER_NAMESPACE_BEGIN

namespace engine::impl {

TaskContext& Awaiter::CastToTaskContext() noexcept {
    UASSERT(type_ == StaticType::kTaskContext);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast)
    return static_cast<TaskContext&>(*this);
}

void Awaiter::NotifyAndDisposeTaskContext(Awaiter* self, std::uintptr_t context) noexcept {
    boost::intrusive_ptr<TaskContext> task_context(&self->CastToTaskContext(), /*add_ref=*/false);
    TaskContext::Wakeup(std::move(task_context), TaskContext::WakeupSource::kNotify, static_cast<Epoch>(context));
}

void Awaiter::DisposeWithoutNotificationTaskContext(Awaiter* self) noexcept {
    intrusive_ptr_release(&self->CastToTaskContext());
}

void PolymorphicAwaiter::ImplMovePolymorphicAwaiterVirtualTableToCpp() {}

}  // namespace engine::impl

USERVER_NAMESPACE_END
