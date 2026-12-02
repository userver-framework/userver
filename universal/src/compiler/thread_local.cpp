#include <userver/compiler/thread_local.hpp>

#include <cstddef>

#include <userver/utils/assert.hpp>

USERVER_NAMESPACE_BEGIN

namespace compiler::impl {

namespace {

std::size_t& CoroutineSwitchBansCount() noexcept {
    thread_local std::size_t count{0};
    return impl::GetThreadLocal([]() noexcept -> auto& { return count; });
}

}  // namespace

bool AreCoroutineSwitchesAllowed() noexcept { return CoroutineSwitchBansCount() == 0; }

void IncrementLocalCoroutineSwitchBans() noexcept { ++CoroutineSwitchBansCount(); }

void DecrementLocalCoroutineSwitchBans() noexcept {
    auto& block_count = CoroutineSwitchBansCount();
    UASSERT(block_count != 0);
    --block_count;
}

}  // namespace compiler::impl

USERVER_NAMESPACE_END
