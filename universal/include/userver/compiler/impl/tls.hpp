#pragma once

#include <memory>
#include <type_traits>

USERVER_NAMESPACE_BEGIN

namespace compiler::impl {

/// @brief Gets the current thread's instance of a thread-local variable.
///
/// The getter must be empty and default-constructible (e.g. a captureless lambda).
/// It must look up the thread-local variable when called and return an lvalue reference.
/// Reacquire the reference after every coroutine context switch.
template <typename GetterFunc>
[[gnu::noinline]] auto& GetThreadLocal(GetterFunc) noexcept(noexcept(GetterFunc{}())) {
    static_assert(std::is_empty_v<GetterFunc>);
    // Implementation note: this 'asm' and 'noinline' prevent the compiler
    // from caching the TLS address across a coroutine context switch.
    // The general approach is taken from:
    // https://github.com/qemu/qemu/blob/stable-8.2/include/qemu/coroutine-tls.h#L153
    auto* ptr = std::addressof(GetterFunc{}());
    // clang-format off
    // NOLINTNEXTLINE(hicpp-no-assembler)
    asm volatile("" : "+rm" (ptr));
    // clang-format on
    return *ptr;
}

}  // namespace compiler::impl

USERVER_NAMESPACE_END
