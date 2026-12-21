#pragma once

/// @file userver/engine/io/operations.hpp
/// @brief Awaitable stream operations.

#include <cstddef>
#include <cstdint>
#include <span>

#include <userver/compiler/impl/lifetime.hpp>
#include <userver/engine/awaitable.hpp>
#include <userver/engine/deadline.hpp>

USERVER_NAMESPACE_BEGIN

namespace engine::io {

class ReadableBase;

/// @brief A single receive started by @ref engine::io::ReadableBase::StartRecv.
///
/// Until the receive finishes, keep the stream and buffer alive. Do not move or read from the stream or use the buffer.
/// You can wait again after removing an awaiter. Remove the operation from @ref engine::WaitAnyContext before
/// consuming, moving or destroying it. Destroying a pending operation cancels the receive.
class [[nodiscard]] RecvOperation final {
public:
    RecvOperation(const RecvOperation&) = delete;
    RecvOperation(RecvOperation&& other) noexcept;
    RecvOperation& operator=(const RecvOperation&) = delete;
    RecvOperation& operator=(RecvOperation&&) = delete;
    ~RecvOperation() = default;

    /// @brief Read up to the requested number of bytes. Always consumes the operation and propagates stream errors.
    /// @returns The number of bytes read, or zero on EOF or for an empty buffer.
    /// @throws engine::io::IoTimeout if the deadline expires while waiting for data.
    /// @throws engine::io::IoCancelled if the task is cancelled while waiting.
    [[nodiscard]] std::size_t Get(Deadline deadline = {});

    /// Cancel and consume the operation. Returns the number of bytes already received, or zero for a deferred read.
    [[nodiscard]] std::size_t CancelAndWait() noexcept;

    /// Return a ready token for an empty buffer. Otherwise, return the stream's readability token, which may be empty.
    /// Even after a readiness notification, @ref engine::io::RecvOperation::Get may need to wait for more data.
    AwaitableToken GetAwaitableToken() noexcept USERVER_IMPL_LIFETIME_BOUND;

private:
    friend class ReadableBase;
    friend class Socket;

    enum class Mode : std::uint8_t { kReadSome, kWaitReadableFirst };

    RecvOperation(ReadableBase& stream, std::span<std::byte> buffer, Mode mode) noexcept;

    ReadableBase* stream_;
    const std::span<std::byte> buffer_;
    const Mode mode_;
};

}  // namespace engine::io

USERVER_NAMESPACE_END
