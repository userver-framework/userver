#pragma once

#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include <userver/engine/awaitable.hpp>
#include <userver/engine/deadline.hpp>
#include <userver/engine/io/common.hpp>
#include <userver/engine/io/operations.hpp>

#include <server/net/connection_config.hpp>

USERVER_NAMESPACE_BEGIN

namespace server::net {

class SocketBufferedReader final {
public:
    SocketBufferedReader(const ConnectionConfig& config, std::string peer_name, engine::io::RwBase& socket);
    SocketBufferedReader(SocketBufferedReader&&) = delete;
    SocketBufferedReader& operator=(const SocketBufferedReader&) = delete;
    SocketBufferedReader& operator=(SocketBufferedReader&&) = delete;
    ~SocketBufferedReader() = default;

    /// Start or reuse a receive. The operation outlives individual WaitAny subscriptions.
    engine::AwaitableToken GetAwaitableToken();

    bool TryRead(int fd);

    std::size_t DoRead(engine::Deadline deadline, int fd);

    /// Stop reading before closing or handing off the socket, preserving any received bytes.
    void CancelRead() noexcept;

    /// Transfer the unread prefix to the new socket owner.
    std::string ExtractPendingData();

    bool IsFull() const noexcept;

    bool IsEmpty() const noexcept;

    std::string_view PeekAsStringView() const noexcept;

    /// Consume the current view without interrupting a pending receive.
    void ResetView() noexcept;

    std::size_t BufferSize() const noexcept;

    const std::string& GetPeerName() const noexcept;

private:
    engine::io::RecvOperation& StartRead();

    const std::chrono::seconds keepalive_timeout_{};
    const std::string peer_name_;
    engine::io::RwBase& socket_;
    std::string pending_data_;
    // The parser sees [begin_, end_). A pending receive owns the tail starting at end_.
    std::size_t begin_{0};
    std::size_t end_{0};
    std::optional<engine::io::RecvOperation> read_;
};

}  // namespace server::net

USERVER_NAMESPACE_END
