#pragma once

#include <algorithm>
#include <utility>
#include <vector>

#include <engine/task/task_context.hpp>
#include <userver/engine/awaitable.hpp>
#include <userver/engine/impl/context_accessor.hpp>
#include <userver/utils/fast_scope_guard.hpp>
#include <userver/utils/span.hpp>

USERVER_NAMESPACE_BEGIN

namespace engine::impl {

class WaitAnyAwaitable final : public WeakAwaitable {
public:
    explicit WaitAnyAwaitable(utils::span<AwaitableToken> targets)
        : targets_(targets)
    {}

    bool IsReady() const noexcept override {
        return std::ranges::all_of(targets_, [](const AwaitableToken& target) {
            return target.IsEmpty() || target.GetAwaitable(utils::impl::InternalTag{}).IsReady();
        });
    }

    void TryAppendAwaiter(AwaiterPtr& awaiter, std::uintptr_t context) override {
        auto& task = awaiter->CastToTaskContext();
        for (auto& target : targets_) {
            if (target.IsEmpty()) {
                continue;
            }
            auto& awaitable = target.GetAwaitable(utils::impl::InternalTag{});

            auto awaiter_copy = task.AsAwaiterPtr();
            utils::FastScopeGuard disable_wakeups([this, &target, &task, &awaiter_copy, context]() noexcept {
                task.ReleaseLocalAwaiter(std::move(awaiter_copy));
                auto removed = DoDisableWakeups(utils::span{targets_.data(), &target}, task, context);
                task.ReleaseLocalAwaiter(std::move(removed));
            });

            // TryAppendAwaiter might throw.
            awaitable.TryAppendAwaiter(awaiter_copy, context);
            if (awaiter_copy != nullptr) {  // target is ready.
                return;
            }

            disable_wakeups.Release();
        }

        // Mark that the compound awaitable is not ready. A possible optimization (not performed currently)
        // is to pass `awaiter` to the last target directly instead of copying it.
        task.ReleaseLocalAwaiter(std::move(awaiter));
    }

    AwaiterPtr RemoveAwaiter(Awaiter& awaiter, std::uintptr_t context) noexcept override {
        return DoDisableWakeups(targets_, awaiter.CastToTaskContext(), context);
    }

private:
    static AwaiterPtr DoDisableWakeups(utils::span<AwaitableToken> targets, TaskContext& task, std::uintptr_t context)
        noexcept {
        AwaiterPtr compound_removal_result;
        bool removed_before_notification = true;

        for (const auto& target : targets) {
            if (target.IsEmpty()) {
                continue;
            }
            auto& awaitable = target.GetAwaitable(utils::impl::InternalTag{});

            task.ReleaseLocalAwaiter(std::move(compound_removal_result));
            compound_removal_result = awaitable.RemoveAwaiter(task, context);
            removed_before_notification &= (compound_removal_result != nullptr);
        }

        if (!removed_before_notification) {
            task.ReleaseLocalAwaiter(std::move(compound_removal_result));
            return {};
        }
        return compound_removal_result;
    }

    const utils::span<AwaitableToken> targets_;
};

inline bool AreUniqueValues(utils::span<AwaitableToken> targets) {
    std::vector<AwaitableToken> sorted;
    sorted.reserve(targets.size());
    std::ranges::copy_if(targets, std::back_inserter(sorted), [](const auto& target) { return !target.IsEmpty(); });
    std::ranges::sort(sorted, {}, [](const auto& target) { return &target.GetAwaitable(utils::impl::InternalTag{}); });
    return std::ranges::adjacent_find(sorted) == sorted.end();
}

}  // namespace engine::impl

USERVER_NAMESPACE_END
