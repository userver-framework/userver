#pragma once

#include <y_absl/status/status.h>
#include <y_absl/status/statusor.h>

#include <array>
#include <climits>
#include <cstddef>
#include <optional>
#include <span>
#include <utility>

#include <sys/socket.h>
#include <sys/uio.h>

#include <grpc/event_engine/event_engine.h>

#include <userver/utils/assert.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::impl::event_engine {

struct PosixTcpOptions;
struct AcceptedSocket;

class MsgHdr final {
public:
    struct TcpInqBuffer {
        static constexpr std::size_t kBufferSize = CMSG_SPACE(sizeof(int));
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init)
        alignas(cmsghdr) std::array<char, kBufferSize> buffer;
    };

    // The iovec array and its buffers must remain valid through each SendMsg or RecvMsg call.
    explicit MsgHdr(std::span<const iovec> iov) noexcept {
        UASSERT(0 < iov.size() && iov.size() <= IOV_MAX);
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
        msg_.msg_iov = const_cast<iovec*>(iov.data());
        msg_.msg_iovlen = iov.size();
    }

    MsgHdr(const MsgHdr&) = delete;
    MsgHdr& operator=(const MsgHdr&) = delete;

    // Keep the attached buffer alive through RecvMsg() and the subsequent GetTcpInq().
    void SetTcpInqBuffer(TcpInqBuffer& tcp_inq_buffer) noexcept {
        msg_.msg_control = tcp_inq_buffer.buffer.data();
        msg_.msg_controllen = tcp_inq_buffer.buffer.size();
    }

    [[nodiscard]] std::optional<int> GetTcpInq() const noexcept;

    [[nodiscard]] msghdr& GetNative() noexcept { return msg_; }

    [[nodiscard]] const msghdr& GetNative() const noexcept { return msg_; }

private:
    msghdr msg_{};
};

class [[nodiscard]] NonblockingSocket final {
public:
    using ResolvedAddress = grpc_event_engine::experimental::EventEngine::ResolvedAddress;

    NonblockingSocket() = default;
    explicit NonblockingSocket(int fd) noexcept;
    NonblockingSocket(NonblockingSocket&& other) noexcept : fd_(std::exchange(other.fd_, kInvalidFd)) {}
    NonblockingSocket& operator=(NonblockingSocket&& other) noexcept;
    NonblockingSocket(const NonblockingSocket&) = delete;
    NonblockingSocket& operator=(const NonblockingSocket&) = delete;
    ~NonblockingSocket() { Close(); }

    static std::optional<NonblockingSocket> Create(int family) noexcept;

    [[nodiscard]] bool IsValid() const noexcept { return fd_ >= 0; }
    [[nodiscard]] int Fd() const noexcept { return fd_; }
    [[nodiscard]] int Release() && noexcept { return std::exchange(fd_, kInvalidFd); }
    void Close() noexcept;

    y_absl::Status SetSocketLowLatency(int low_latency) const noexcept;
    y_absl::Status SetSocketReuseAddr(int reuse) const noexcept;
    y_absl::Status SetSocketReusePort(int reuse) const noexcept;
    bool SetSocketDualStack() const noexcept;
    y_absl::Status SetSocketRcvBuf(int buffer_size_bytes) const noexcept;
    bool SetSocketTcpInq() const noexcept;
    void TrySetSocketTcpUserTimeout(const PosixTcpOptions& options) const noexcept;
    y_absl::Status Bind(const ResolvedAddress& addr) const noexcept;
    y_absl::Status Listen(int backlog) const noexcept;
    y_absl::StatusOr<ResolvedAddress> LocalAddress() const noexcept;
    y_absl::StatusOr<ResolvedAddress> PeerAddress() const noexcept;
    std::optional<AcceptedSocket> Accept4() const noexcept;

    [[nodiscard]] std::optional<std::size_t> RecvMsg(MsgHdr& message) const;

    [[nodiscard]] std::optional<std::size_t> SendMsg(const MsgHdr& message) const;

private:
    static constexpr int kInvalidFd = -1;
    int fd_{kInvalidFd};
};

struct AcceptedSocket final {
    NonblockingSocket sock;
    NonblockingSocket::ResolvedAddress addr;
};

}  // namespace ugrpc::impl::event_engine

USERVER_NAMESPACE_END
