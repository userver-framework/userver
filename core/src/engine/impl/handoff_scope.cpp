#include <userver/engine/impl/handoff_scope.hpp>

#include <engine/task/task_context.hpp>
#include <userver/utils/assert.hpp>

USERVER_NAMESPACE_BEGIN

namespace engine::impl {

HandoffScope::HandoffScope() noexcept
    : context_(current_task::GetCurrentTaskContextUnchecked()),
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
