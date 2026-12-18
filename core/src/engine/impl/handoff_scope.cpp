#include <userver/engine/impl/handoff_scope.hpp>

#include <engine/task/task_context.hpp>
#include <engine/task/task_processor.hpp>
#include <userver/utils/assert.hpp>

USERVER_NAMESPACE_BEGIN

namespace engine::impl {

namespace {

TaskContext* GetHandoffScopeTaskContext() noexcept {
    auto* const current = current_task::GetCurrentTaskContextUnchecked();
    return current && current->GetTaskProcessor().IsHandoffScopeEnabled() ? current : nullptr;
}

}  // namespace

HandoffScope::HandoffScope() noexcept
    : context_(GetHandoffScopeTaskContext()),
      was_handoff_allowed_(context_ && context_->GetAndSetHandoffAllowed(true))
{}

HandoffScope::~HandoffScope() {
    if (context_) {
        UASSERT(context_->IsCurrent());
        context_->GetAndSetHandoffAllowed(was_handoff_allowed_);
    }
}

}  // namespace engine::impl

USERVER_NAMESPACE_END
