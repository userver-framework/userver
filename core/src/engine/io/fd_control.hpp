#pragma once

#include <sys/uio.h>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cstddef>
#include <optional>
#include <string_view>

#include <boost/container/small_vector.hpp>

#include <userver/compiler/impl/lifetime.hpp>
#include <userver/engine/io/exception.hpp>
#include <userver/engine/io/fd_control_holder.hpp>
#include <userver/engine/io/fd_poller.hpp>
#include <userver/engine/mutex.hpp>
#include <userver/engine/task/cancel.hpp>
#include <userver/logging/log.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/iovec_advance.hpp>

#include <engine/task/task_context.hpp>
#include <userver/engine/impl/wait_list_fwd.hpp>

USERVER_NAMESPACE_BEGIN

namespace engine::io::impl {

/// I/O operation transfer mode
///
/// A note about `TransferMode::kPartial`:
/// OS developers are very smart people and they understand that syscalls
/// are expensive, so they will try their best to return/send as much data as
/// possible in one go.
/// `TransferMode::kPartial` might lead to very noticeable overhead in syscalls
/// if used carelessly, so you are encouraged to stop for a second and think
/// whether you really need this mode.
enum class TransferMode {
    kPartial,  ///< operation may complete after transferring any amount of data
    kWhole,    ///< operation may complete only after the whole buffer is
               ///< transferred
    kOnce,     ///< operation will complete after the first successful transfer
};

/// Return HandleError in PerformIo
enum class ErrorMode {
    kProcessed,  ///< continue execute operation
    kFatal,      ///< break execute operation
};

/// Return TryHandleNoblockError in PerformNoblockIo
enum class NoblockErrorMode {
    kRetry,       ///< repeat the interrupted syscall
    kWouldBlock,  ///< no progress is possible without waiting
};

class FdControl;

class Direction final {
public:
    using Kind = FdPoller::Kind;
    using State = FdPoller::State;

    class SingleUserGuard final {
    public:
#ifdef NDEBUG
        constexpr explicit SingleUserGuard(Direction&) noexcept {}
#else
        explicit SingleUserGuard(Direction& dir);
        ~SingleUserGuard();

    private:
        Direction& dir_;
#endif
    };

    Direction(const Direction&) = delete;
    Direction(Direction&&) = delete;
    Direction& operator=(const Direction&) = delete;
    Direction& operator=(Direction&&) = delete;
    ~Direction() = default;

    explicit operator bool() const noexcept { return static_cast<bool>(poller_); }
    bool IsValid() const noexcept { return poller_.IsValid(); }

    int Fd() const noexcept { return poller_.GetFd(); }

    [[nodiscard]] bool Wait(Deadline deadline) { return poller_.Wait(deadline).has_value(); }

    void ResetReady() noexcept { poller_.ResetReady(); }

    // (IoFunc*)(int, void*, size_t), e.g. read
    template <typename IoFunc, typename... Context>
    size_t PerformIo(
        SingleUserGuard& guard,
        IoFunc&& io_func,
        void* buf,
        size_t len,
        TransferMode mode,
        Deadline deadline,
        const Context&... context
    );

    template <typename IoFunc, typename... Context>
    size_t PerformIoV(
        SingleUserGuard& guard,
        IoFunc&& io_func,
        const struct iovec* list,
        std::size_t list_size,
        TransferMode mode,
        Deadline deadline,
        const Context&... context
    );

    // (IoFunc*)(int, void*, size_t), e.g. read
    template <typename IoFunc, typename... Context>
    std::optional<size_t> PerformNoblockIo(
        SingleUserGuard& guard,
        IoFunc&& io_func,
        void* buf,
        size_t len,
        const Context&... context
    );

    template <typename IoFunc, typename... Context>
    std::optional<size_t> PerformNoblockIoV(
        SingleUserGuard& guard,
        IoFunc&& io_func,
        const struct iovec* list,
        std::size_t list_size,
        const Context&... context
    );

    engine::AwaitableToken GetAwaitableToken() noexcept USERVER_IMPL_LIFETIME_BOUND {
        return poller_.GetAwaitableToken();
    }

private:
    friend class FdControl;

    explicit Direction(const ev::ThreadControl& control)
        : poller_(control)
    {}

    void Reset(int fd, Kind kind) { poller_.Reset(fd, kind); }

    // does not notify
    void Invalidate() { poller_.Invalidate(); }

    template <typename IoFunc, typename... Context>
    size_t PerformIoVMutatingTrampoline(
        IoFunc&& io_func,
        utils::IovIter iter,
        TransferMode mode,
        Deadline deadline,
        const Context&... context
    );

    template <typename IoFunc, typename... Context>
    size_t PerformIoVMutating(
        IoFunc&& io_func,
        struct iovec* list,
        std::size_t list_size,
        TransferMode mode,
        Deadline deadline,
        const Context&... context
    );

    template <typename... Context>
    ErrorMode TryHandleError(
        int error_code,
        size_t processed_bytes,
        TransferMode mode,
        Deadline deadline,
        Context&... context
    );

    template <typename... Context>
    NoblockErrorMode TryHandleNoblockError(int error_code, Context&... context);

    template <typename... Context>
    [[noreturn]] void HandleIoSystemError(int error_code, std::string_view operation, Context&... context);

    FdPoller poller_;
};

class FdControl final {
public:
    // fd will be silently forced to nonblocking mode
    static FdControlHolder Adopt(int fd);

    explicit FdControl(const ev::ThreadControl& control);
    ~FdControl();

    explicit operator bool() const { return IsValid(); }
    bool IsValid() const { return read_.IsValid(); }

    int Fd() const noexcept { return read_.Fd(); }

    Direction& Read() {
        UASSERT(IsValid());
        return read_;
    }
    Direction& Write() {
        UASSERT(IsValid());
        return write_;
    }

    void Close();

    // does not close, must have no waiting in progress
    void Invalidate();

private:
    Direction read_;
    Direction write_;
};

template <typename IoFunc, typename... Context>
size_t Direction::PerformIo(
    SingleUserGuard&,
    IoFunc&& io_func,
    void* buf,
    size_t len,
    TransferMode mode,
    Deadline deadline,
    const Context&... context
) {
    char* const begin = static_cast<char*>(buf);
    char* const end = begin + len;

    char* pos = begin;

    while (pos < end) {
        auto chunk_size = io_func(Fd(), pos, end - pos);

        if (chunk_size > 0) {
            pos += chunk_size;
            if (mode == TransferMode::kOnce) {
                break;
            }
        } else if (!chunk_size || TryHandleError(errno, pos - begin, mode, deadline, context...) == ErrorMode::kFatal) {
            break;
        }
    }
    return pos - begin;
}

template <typename IoFunc, typename... Context>
size_t Direction::PerformIoV(
    SingleUserGuard&,
    IoFunc&& io_func,
    const struct iovec* list,
    std::size_t list_size,
    TransferMode mode,
    Deadline deadline,
    const Context&... context
) {
    if (list_size == 0) {
        return 0;
    }

    std::size_t processed_bytes = 0;
    do {
        const auto chunk_size = io_func(Fd(), list, (list_size < IOV_MAX ? list_size : IOV_MAX));

        if (chunk_size > 0) {
            processed_bytes += chunk_size;
            if (mode == TransferMode::kOnce) {
                break;
            }

            utils::IovIter iter{list, list_size};
            utils::Advance(iter, chunk_size);
            if (0 == iter.iov_offset) {
                list = iter.iov;
                list_size = iter.iov_size;
            } else [[unlikely]] {
                // we need modify `list` item
                return processed_bytes +
                       PerformIoVMutatingTrampoline(std::forward<IoFunc>(io_func), iter, mode, deadline, context...);
            }
        } else if (!chunk_size ||
                   TryHandleError(errno, processed_bytes, mode, deadline, context...) == ErrorMode::kFatal)
        {
            break;
        }
    } while (list_size != 0);
    return processed_bytes;
}

template <typename IoFunc, typename... Context>
std::optional<size_t> Direction::PerformNoblockIo(
    SingleUserGuard&,
    IoFunc&& io_func,
    void* buf,
    size_t len,
    const Context&... context
) {
    for (;;) {
        const auto chunk_size = io_func(Fd(), buf, len);
        if (chunk_size >= 0) {
            return static_cast<size_t>(chunk_size);
        }
        if (TryHandleNoblockError(errno, context...) == NoblockErrorMode::kWouldBlock) {
            return std::nullopt;
        }
    }
}

template <typename IoFunc, typename... Context>
std::optional<size_t> Direction::PerformNoblockIoV(
    SingleUserGuard&,
    IoFunc&& io_func,
    const struct iovec* list,
    std::size_t list_size,
    const Context&... context
) {
    const auto* const first_nonempty = std::find_if(list, list + list_size, [](const struct iovec& buffer) {
        return buffer.iov_len != 0;
    });
    list_size -= static_cast<std::size_t>(first_nonempty - list);
    list = first_nonempty;
    if (list_size == 0) {
        return 0;
    }

    for (;;) {
        const auto chunk_size = io_func(Fd(), list, (list_size < IOV_MAX ? list_size : IOV_MAX));
        if (chunk_size >= 0) {
            return static_cast<size_t>(chunk_size);
        }
        if (TryHandleNoblockError(errno, context...) == NoblockErrorMode::kWouldBlock) {
            return std::nullopt;
        }
    }
}

template <typename IoFunc, typename... Context>
size_t Direction::PerformIoVMutatingTrampoline(
    IoFunc&& io_func,
    utils::IovIter iter,
    TransferMode mode,
    Deadline deadline,
    const Context&... context
) {
    static constexpr std::size_t kReasonableSize = 1024 / sizeof(struct iovec);  // 1KB for the on stack buffer
    boost::container::small_vector<struct iovec, kReasonableSize> buffer_mutable(iter.iov, iter.iov + iter.iov_size);
    utils::Advance(buffer_mutable[0], iter.iov_offset);
    return PerformIoVMutating(
        std::forward<IoFunc>(io_func),
        buffer_mutable.data(),
        buffer_mutable.size(),
        mode,
        deadline,
        context...
    );
}

template <typename IoFunc, typename... Context>
size_t Direction::PerformIoVMutating(
    IoFunc&& io_func,
    struct iovec* list,
    std::size_t list_size,
    TransferMode mode,
    Deadline deadline,
    const Context&... context
) {
    if (list_size == 0) {
        return 0;
    }

    std::size_t processed_bytes = 0;
    do {
        const auto chunk_size = io_func(Fd(), list, (list_size < IOV_MAX ? list_size : IOV_MAX));

        if (chunk_size > 0) {
            processed_bytes += chunk_size;

            utils::IovIter iter{list, list_size};
            utils::Advance(iter, chunk_size);
            list += (iter.iov - list);
            list_size = iter.iov_size;
            if (0 < iter.iov_offset) [[unlikely]] {
                utils::Advance(*list, iter.iov_offset);
            }
        } else if (!chunk_size ||
                   TryHandleError(errno, processed_bytes, mode, deadline, context...) == ErrorMode::kFatal)
        {
            break;
        }
    } while (list_size != 0);

    return processed_bytes;
}

constexpr bool IsRetryableIoError(int error_code) noexcept {
#if EWOULDBLOCK != EAGAIN
    return error_code == EWOULDBLOCK || error_code == EAGAIN;
#else
    return error_code == EWOULDBLOCK;
#endif
}

template <typename... Context>
ErrorMode Direction::TryHandleError(
    int error_code,
    size_t processed_bytes,
    TransferMode mode,
    Deadline deadline,
    Context&... context
) {
    if (error_code == EINTR) {
        return ErrorMode::kProcessed;
    }
    if (engine::io::impl::IsRetryableIoError(error_code)) {
        if (processed_bytes != 0 && mode != TransferMode::kWhole) {
            return ErrorMode::kFatal;
        }
        if (current_task::ShouldCancel()) {
            throw(IoCancelled(/*bytes_transferred =*/processed_bytes) << ... << context);
        }
        if (!poller_.Wait(deadline)) {
            if (current_task::ShouldCancel()) {
                throw(IoCancelled(/*bytes_transferred =*/processed_bytes) << ... << context);
            } else {
                throw(IoTimeout(/*bytes_transferred =*/processed_bytes) << ... << context);
            }
        }
        if (!IsValid()) {
            throw((IoException() << "Fd closed during ") << ... << context);
        }
    } else {
        if (processed_bytes != 0) {
            return ErrorMode::kFatal;
        }
        HandleIoSystemError(error_code, "Direction::PerformIo", context...);
    }
    return ErrorMode::kProcessed;
}

template <typename... Context>
NoblockErrorMode Direction::TryHandleNoblockError(int error_code, Context&... context) {
    if (error_code == EINTR) {
        return NoblockErrorMode::kRetry;
    }
    if (engine::io::impl::IsRetryableIoError(error_code)) {
        return NoblockErrorMode::kWouldBlock;
    }
    HandleIoSystemError(error_code, "Direction::PerformNoblockIo", context...);
}

template <typename... Context>
void Direction::HandleIoSystemError(int error_code, std::string_view operation, Context&... context) {
    IoSystemError ex(error_code, operation);
    ex << "Error while ";
    (ex << ... << context);
    ex << ", fd=" << Fd();
    auto log_level = logging::Level::kError;
    if (error_code == ECONNRESET || error_code == EPIPE) {
        log_level = logging::Level::kInfo;
    }
    LOG(log_level) << ex;
    throw std::move(ex);
}

}  // namespace engine::io::impl

USERVER_NAMESPACE_END
