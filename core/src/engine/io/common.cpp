#include <userver/engine/io/common.hpp>

#include <cstddef>
#include <span>

#include <userver/engine/io/operations.hpp>

USERVER_NAMESPACE_BEGIN

namespace engine::io {

// Forcing vtable instantiation only in this translation unit
ReadAwaiter::~ReadAwaiter() = default;

ReadableBase::~ReadableBase() = default;

RecvOperation ReadableBase::StartRecv(std::span<std::byte> buffer) & {
    return RecvOperation{*this, buffer, RecvOperation::Mode::kReadSome};
}

WriteAwaiter::~WriteAwaiter() = default;

WritableBase::~WritableBase() = default;

RwBase::~RwBase() = default;

}  // namespace engine::io

USERVER_NAMESPACE_END
