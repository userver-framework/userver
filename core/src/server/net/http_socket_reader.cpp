#include <server/net/http_socket_reader.hpp>

#include <span>
#include <utility>

#include <userver/logging/log.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/fast_scope_guard.hpp>

USERVER_NAMESPACE_BEGIN

namespace server::net {

SocketBufferedReader::SocketBufferedReader(
    const ConnectionConfig& config,
    std::string peer_name,
    engine::io::RwBase& socket
)
    : keepalive_timeout_(config.keepalive_timeout),
      peer_name_(std::move(peer_name)),
      socket_(socket)
{
    pending_data_.resize(config.in_buffer_size);
}

engine::io::RecvOperation& SocketBufferedReader::StartRead() {
    UASSERT(!IsFull());
    if (!read_) {
        const auto buffer = std::as_writable_bytes(std::span{pending_data_});
        read_.emplace(socket_.StartRecv(buffer.subspan(end_)));
    }
    return *read_;
}

engine::AwaitableToken SocketBufferedReader::GetAwaitableToken() {
    if (IsFull()) {
        return engine::MakeReadyAwaitableToken();
    }
    return StartRead().GetAwaitableToken();
}

bool SocketBufferedReader::TryRead(int fd) {
    if (IsFull()) {
        // Buffer is full => force that we read it.
        return true;
    }
    return DoRead(engine::Deadline::FromDuration(keepalive_timeout_), fd) > 0;
}

std::size_t SocketBufferedReader::DoRead(engine::Deadline deadline, int fd) {
    UASSERT(!IsFull());
    const utils::FastScopeGuard clear_read{[this]() noexcept { read_.reset(); }};
    const auto count = StartRead().Get(deadline);
    end_ += count;
    if (count > 0) {
        LOG_TRACE() << "Received " << BufferSize() << " byte(s) from " << GetPeerName() << " on fd " << fd;
    } else {
        LOG_TRACE() << "Peer " << GetPeerName() << " on fd " << fd << " closed connection or the connection timed out";
    }
    return count;
}

void SocketBufferedReader::CancelRead() noexcept {
    if (read_) {
        end_ += read_->CancelAndWait();
        read_.reset();
    }
}

std::string SocketBufferedReader::ExtractPendingData() {
    UASSERT(!read_);
    pending_data_.resize(end_);
    pending_data_.erase(0, begin_);
    ResetView();
    return std::move(pending_data_);
}

std::string_view SocketBufferedReader::PeekAsStringView() const noexcept {
    return {pending_data_.data() + begin_, BufferSize()};
}

void SocketBufferedReader::ResetView() noexcept {
    if (!read_) {
        end_ = 0;
    }
    begin_ = end_;
}

bool SocketBufferedReader::IsEmpty() const noexcept { return begin_ == end_; }

bool SocketBufferedReader::IsFull() const noexcept { return end_ == pending_data_.size(); }

std::size_t SocketBufferedReader::BufferSize() const noexcept { return end_ - begin_; }

const std::string& SocketBufferedReader::GetPeerName() const noexcept { return peer_name_; }

}  // namespace server::net

USERVER_NAMESPACE_END
