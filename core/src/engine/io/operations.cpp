#include <userver/engine/io/operations.hpp>

#include <cstddef>
#include <span>
#include <utility>

#include <userver/engine/io/common.hpp>
#include <userver/engine/io/exception.hpp>
#include <userver/engine/task/cancel.hpp>
#include <userver/utils/assert.hpp>

USERVER_NAMESPACE_BEGIN

namespace engine::io {

RecvOperation::RecvOperation(ReadableBase& stream, std::span<std::byte> buffer, Mode mode) noexcept
    : stream_(&stream),
      buffer_(buffer),
      mode_(mode)
{}

RecvOperation::RecvOperation(RecvOperation&& other) noexcept
    : stream_(std::exchange(other.stream_, nullptr)),
      buffer_(other.buffer_),
      mode_(other.mode_)
{}

AwaitableToken RecvOperation::GetAwaitableToken() noexcept {
    UASSERT(stream_);
    if (buffer_.empty()) {
        return engine::MakeReadyAwaitableToken();
    }
    return stream_->GetAwaitableToken();
}

std::size_t RecvOperation::CancelAndWait() noexcept {
    UASSERT(stream_);
    stream_ = nullptr;
    return 0;
}

std::size_t RecvOperation::Get(Deadline deadline) {
    UASSERT(stream_);
    auto& stream = *std::exchange(stream_, nullptr);
    if (buffer_.empty()) {
        return 0;
    }

    // On idle sockets, waiting first saves a recv syscall that would return EAGAIN.
    if (mode_ == Mode::kWaitReadableFirst && deadline != Deadline::Passed() && !stream.WaitReadable(deadline)) {
        if (current_task::ShouldCancel()) {
            throw IoCancelled();
        }
        throw IoTimeout();
    }
    return stream.ReadSome(buffer_.data(), buffer_.size_bytes(), deadline);
}

}  // namespace engine::io

USERVER_NAMESPACE_END
