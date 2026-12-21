#include <userver/engine/io/tls_wrapper.hpp>

#include <algorithm>
#include <atomic>
#include <exception>
#include <memory>

#include <fmt/format.h>
#include <openssl/bio.h>
#include <openssl/ssl.h>

#include <userver/crypto/openssl.hpp>
#include <userver/engine/io/exception.hpp>
#include <userver/engine/mutex.hpp>
#include <userver/engine/task/cancel.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/fast_scope_guard.hpp>
#include <userver/utils/ip.hpp>

#include <crypto/helpers.hpp>
#include <engine/io/fd_control.hpp>

USERVER_NAMESPACE_BEGIN

namespace engine::io {
namespace {

struct SslDeleter {
    void operator()(SSL* ssl) const noexcept { SSL_free(ssl); }
};
using Ssl = std::unique_ptr<SSL, SslDeleter>;

struct BioDeleter {
    void operator()(BIO* bio) const noexcept { BIO_free_all(bio); }
};
using Bio = std::unique_ptr<BIO, BioDeleter>;

#if OPENSSL_VERSION_NUMBER < 0x010100000L
int SSL_read_ex(SSL* ssl, void* data, size_t len, size_t* bytes_read) {
    auto ret = SSL_read(ssl, data, len);
    if (ret > 0) {
        *bytes_read = ret;
        return 1;
    }
    return ret;  // can return -1 but it's required for error processing in 1.0
}

int SSL_peek_ex(SSL* ssl, void* data, size_t len, size_t* bytes_read) {
    auto ret = SSL_peek(ssl, data, len);
    if (ret > 0) {
        *bytes_read = ret;
        return 1;
    }
    return ret;  // can return -1 but it's required for error processing in 1.0
}

int SSL_write_ex(SSL* ssl, const void* data, size_t len, size_t* bytes_written) {
    auto ret = SSL_write(ssl, data, len);
    if (ret > 0) {
        *bytes_written = ret;
        return 1;
    }
    return ret;  // can return -1 but it's required for error processing in 1.0
}
#endif

enum InterruptAction {
    kPass,
    kFail,
};

// One full TLS record with overhead, same as the OpenSSL default for a BIO pair.
constexpr size_t kBioPairBufferSize = 17 * 1024;

[[noreturn]] void ThrowLockWaitFailure() {
    if (engine::current_task::ShouldCancel()) {
        throw IoCancelled();
    }
    throw IoTimeout();
}

}  // namespace

class TlsWrapper::ReadContextAccessor final : public engine::impl::AwaitableBase {
public:
    explicit ReadContextAccessor(TlsWrapper::Impl& impl);

    bool IsReady() const noexcept override;

    void TryAppendAwaiter(engine::impl::AwaiterPtr& awaiter, std::uintptr_t context) override;

    engine::impl::AwaiterPtr RemoveAwaiter(engine::impl::Awaiter& awaiter, std::uintptr_t context) noexcept override;

    std::exception_ptr GetErrorResult() const noexcept override;

    engine::AwaitableToken GetSocketReadAwaitableToken() const noexcept;

    TlsWrapper::Impl& impl;
};

class TlsWrapper::Impl {
public:
    explicit Impl(Socket&& socket)
        : socket(std::move(socket)),
          read_accessor(*this)
    {
        if (!this->socket) {
            throw TlsException("Cannot use an invalid socket for TLS");
        }
    }

    Impl(Impl&& other) noexcept
        : socket(std::move(other.socket)),
          ssl(std::move(other.ssl)),
          network_bio(std::move(other.network_bio)),
          recv_buffer(std::move(other.recv_buffer)),
          send_buffer(std::move(other.send_buffer)),
          is_broken(other.is_broken.load()),
          has_pending_input(other.has_pending_input.load()),
          has_pending_output(other.has_pending_output.load()),
          read_accessor(*this),
          is_in_shutdown(other.is_in_shutdown)
    {
        UASSERT(ssl);
        UASSERT(SSL_get_rbio(ssl.get()) == SSL_get_wbio(ssl.get()));
    }

    void SetUp(const crypto::SslCtx& ssl_ctx) {
        ssl.reset(SSL_new(static_cast<SSL_CTX*>(ssl_ctx.GetRawSslCtx())));
        if (!ssl) {
            throw TlsException(crypto::FormatSslError("Failed to set up TLS wrapper: SSL_new"));
        }
#if OPENSSL_VERSION_NUMBER < 0x010100000L
        ssl->s3->flags |= SSL3_FLAGS_NO_RENEGOTIATE_CIPHERS;
#endif
        BIO* internal_bio = nullptr;
        BIO* external_bio = nullptr;
        if (1 != BIO_new_bio_pair(&internal_bio, kBioPairBufferSize, &external_bio, kBioPairBufferSize)) {
            throw TlsException(crypto::FormatSslError("Failed to set up TLS wrapper: BIO_new_bio_pair"));
        }
        network_bio.reset(external_bio);
        SSL_set_bio(ssl.get(), internal_bio, internal_bio);
    }

    void ClientConnect(const std::string& server_name, Deadline deadline) {
        // SNI must be a DNS hostname (RFC 6066), not an IP address.
        if (!server_name.empty() && !utils::ip::IsNulTerminatedIpAddress(server_name)) {
            // cast in openssl1.0 macro expansion
            // NOLINTNEXTLINE(cppcoreguidelines-pro-type-cstyle-cast)
            if (1 != SSL_set_tlsext_host_name(ssl.get(), server_name.c_str())) {
                throw TlsException(
                    crypto::FormatSslError("Failed to set up client TLS wrapper: SSL_set_tlsext_host_name")
                );
            }
        }

        Handshake([](SSL* ssl_ptr) { return SSL_connect(ssl_ptr); }, deadline, "Failed to set up client TLS wrapper");
    }

    template <typename HandshakeFunc>
    void Handshake(HandshakeFunc&& handshake, Deadline deadline, const char* context) {
        while (true) {
            int ret = 0;
            int ssl_error = SSL_ERROR_NONE;
            std::string error;
            {
                const std::lock_guard lock(ssl_mutex);
                CheckAlive();
                ret = handshake(ssl.get());
                if (ret != 1) {
                    ssl_error = SSL_get_error(ssl.get(), ret);
                    if (ssl_error != SSL_ERROR_WANT_READ && ssl_error != SSL_ERROR_WANT_WRITE) {
                        if (ssl_error == SSL_ERROR_SYSCALL || ssl_error == SSL_ERROR_SSL) {
                            is_broken = true;
                        }
                        error = crypto::FormatSslError(fmt::format("{} ({})", context, ssl_error));
                    }
                }
                UpdatePending();
            }

            SendFromBio(deadline, /*required=*/true);
            if (ret == 1) {
                return;
            }
            if (ssl_error == SSL_ERROR_WANT_READ) {
                RecvToBio(deadline, /*wait=*/true);
                continue;
            }
            if (ssl_error == SSL_ERROR_WANT_WRITE) {
                continue;
            }
            throw TlsException(std::move(error));
        }
    }

    template <typename SslIoFunc>
    std::optional<size_t> PerformSslIoOptional(SslIoFunc&& io_func, void* buf, size_t len, const char* context) {
        UASSERT(ssl);
        if (!len) {
            return 0;
        }

        char* const begin = static_cast<char*>(buf);
        char* const end = begin + len;

        for (;;) {
            size_t chunk_size = 0;
            int io_ret = 0;
            int ssl_error = SSL_ERROR_NONE;
            std::string error;
            {
                const std::lock_guard lock(ssl_mutex);
                CheckAlive();
                io_ret = io_func(ssl.get(), begin, end - begin, &chunk_size);
                if (io_ret != 1) {
                    ssl_error = SSL_get_error(ssl.get(), io_ret);
                    if (ssl_error == SSL_ERROR_SYSCALL || ssl_error == SSL_ERROR_SSL) {
                        is_broken = true;
                        error = crypto::FormatSslError(std::string{context} + " failed");
                    }
                }
                UpdatePending();
            }

            SendFromBio(Deadline::Passed(), /*required=*/false);
            if (io_ret == 1) {
                return chunk_size;
            }

            switch (ssl_error) {
                case SSL_ERROR_WANT_READ:
                    // The pair is empty. One non-blocking recv, then retry; nothing to read means "no data".
                    if (!RecvToBio(Deadline::Passed(), /*wait=*/false)) {
                        return std::nullopt;
                    }
                    break;

                case SSL_ERROR_WANT_WRITE:
                    return std::nullopt;

                case SSL_ERROR_ZERO_RETURN:
                    return 0;

                case SSL_ERROR_SYSCALL:
                case SSL_ERROR_SSL:
                    throw TlsException(std::move(error));

                default:
                    UINVARIANT(false, fmt::format("Unexpected SSL_ERROR: {}", ssl_error));
            }
        }
    }

    template <typename SslIoFunc>
    size_t PerformSslIo(
        SslIoFunc&& io_func,
        void* buf,
        size_t len,
        impl::TransferMode mode,
        InterruptAction interrupt_action,
        Deadline deadline,
        const char* context
    ) {
        UASSERT(ssl);
        if (!len) {
            return 0;
        }

#ifndef NDEBUG
        ssl_usage_level++;
        const utils::FastScopeGuard ssl_usage_guard([this]() noexcept { --ssl_usage_level; });
#endif

        char* const begin = static_cast<char*>(buf);
        char* const end = begin + len;
        char* pos = begin;
        try {
            while (pos < end && !is_broken) {
                size_t chunk_size = 0;
                int io_ret = 0;
                int ssl_error = SSL_ERROR_NONE;
                std::string error;
                bool peer_closed = false;
                {
                    const std::lock_guard lock(ssl_mutex);
                    CheckAlive();
                    if (SSL_get_shutdown(ssl.get()) & SSL_RECEIVED_SHUTDOWN) {
                        peer_closed = true;
                    } else {
                        io_ret = io_func(ssl.get(), pos, end - pos, &chunk_size);
                        if (io_ret != 1) {
                            ssl_error = SSL_get_error(ssl.get(), io_ret);
                            switch (ssl_error) {
                                // no data or no buffer space yet, or EOF
                                case SSL_ERROR_WANT_READ:
                                case SSL_ERROR_WANT_WRITE:
                                case SSL_ERROR_ZERO_RETURN:
                                    break;

                                // connection breaking errors
                                case SSL_ERROR_SYSCALL:
                                case SSL_ERROR_SSL:
                                    is_broken = true;
                                    error = crypto::FormatSslError(std::string{context} + " failed");
                                    break;

                                // there should not be anything else
                                default:
                                    UINVARIANT(false, fmt::format("Unexpected SSL_ERROR: {}", ssl_error));
                            }
                        }
                    }
                    UpdatePending();
                }

                // SSL_read can queue an alert or close_notify, so flush on the read path too.
                SendFromBio(deadline, interrupt_action == InterruptAction::kFail);
                if (peer_closed) {
                    break;
                }
                if (io_ret == 1) {
                    pos += chunk_size;
                    if (mode != impl::TransferMode::kWhole) {
                        break;
                    }
                } else {
                    switch (ssl_error) {
                        case SSL_ERROR_WANT_READ:
                            // The pair may be full of our ciphertext. A read cannot
                            // accept the peer's record until that ciphertext is sent.
                            if (!RecvToBio(deadline, /*wait=*/true)) {
                                SendFromBio(deadline, /*required=*/true);
                            }
                            break;

                        case SSL_ERROR_WANT_WRITE:
                            // BIO pair buffer is full.
                            SendFromBio(deadline, /*required=*/true);
                            break;

                        case SSL_ERROR_ZERO_RETURN:
                            return pos - begin;

                        case SSL_ERROR_SYSCALL:
                        case SSL_ERROR_SSL:
                            throw TlsException(std::move(error));

                        default:
                            UINVARIANT(false, fmt::format("Unexpected SSL_ERROR: {}", ssl_error));
                    }
                }
            }
        } catch (const IoInterrupted&) {
            if (interrupt_action == InterruptAction::kFail) {
                // Sometimes (when writing) we must either retry the io_func with
                // the same arguments or fail the channel completely. To avoid
                // stalling, we do the latter.
                is_broken = true;
            }
            throw;
        }
        return pos - begin;
    }

    // One close_notify, then push that record into the socket.
    // A full pair buffer needs another SSL_shutdown after the flush.
    void ShutdownUnidirectional() noexcept {
        try {
            const engine::TaskCancellationBlocker block_cancel;
            for (;;) {
                int ret = 0;
                int ssl_error = SSL_ERROR_NONE;
                {
                    const std::lock_guard lock(ssl_mutex);
                    if (!ssl || is_broken) {
                        return;
                    }
                    ret = SSL_shutdown(ssl.get());
                    if (ret < 0) {
                        ssl_error = SSL_get_error(ssl.get(), ret);
                        if (ssl_error == SSL_ERROR_SYSCALL || ssl_error == SSL_ERROR_SSL) {
                            is_broken = true;
                        }
                    }
                    UpdatePending();
                }
                // Send close_notify only if the socket takes it right away: the peer may never read.
                SendFromBio(Deadline::Passed(), /*required=*/true);
                if (ret >= 0 || ssl_error != SSL_ERROR_WANT_WRITE) {
                    return;
                }
            }
        } catch (const std::exception&) {
        }
    }

    void CheckAlive() const {
        if (!ssl || is_broken) {
            throw TlsException("SSL connection is broken");
        }
    }

    // required: wait for send_mutex and propagate a socket error.
    // Otherwise try once; a busy sender or a socket error does not fail the caller.
    void SendFromBio(Deadline deadline, bool required) {
        while (has_pending_output) {
            if (required) {
                if (!send_mutex.try_lock_until(deadline)) {
                    ThrowLockWaitFailure();
                }
            } else if (!send_mutex.try_lock()) {
                return;
            }
            const std::lock_guard send_lock(send_mutex, std::adopt_lock);

            try {
                SendPending(deadline);
            } catch (const IoException&) {
                if (required) {
                    throw;
                }
                return;
            }
        }
    }

    // wait: block in recv_mutex and in the socket. Otherwise try once.
    // false: nothing was read. true: the pair was fed, or the other task already fed it.
    bool RecvToBio(Deadline deadline, bool wait) {
        if (wait) {
            if (!recv_mutex.try_lock_until(deadline)) {
                ThrowLockWaitFailure();
            }
        } else if (!recv_mutex.try_lock()) {
            return false;
        }
        const std::lock_guard recv_lock(recv_mutex, std::adopt_lock);

        const auto space = InputSpace();
        if (space.read_request == 0) {
            // OpenSSL has not asked the pair for input: another task fed it, or SSL_read
            // stopped after a post-handshake message (SSL_MODE_AUTO_RETRY is off). Retry SSL.
            return true;
        }
        const auto request = std::min(space.read_request, space.write_guarantee);
        if (request == 0) {
            // The inbound side of the pair is full until OpenSSL consumes it. Nothing was read.
            return false;
        }
        if (!recv_buffer) {
            recv_buffer = std::make_unique<char[]>(kBioPairBufferSize);
        }

        size_t received = 0;
        try {
            received = socket.RecvSome(recv_buffer.get(), request, wait ? deadline : Deadline::Passed());
        } catch (const IoInterrupted&) {
            if (!wait) {
                return false;
            }
            throw;
        } catch (...) {
            is_broken = true;
            throw;
        }

        const std::lock_guard lock(ssl_mutex);
        if (received == 0) {
            BIO_shutdown_wr(network_bio.get());
        } else {
            const int written = BIO_write(network_bio.get(), recv_buffer.get(), static_cast<int>(received));
            if (written != static_cast<int>(received)) {
                is_broken = true;
                throw TlsException("Failed to pass TLS data to OpenSSL");
            }
        }
        UpdatePending();
        return true;
    }

    void UpdatePending() noexcept {
        if (BIO_ctrl_pending(network_bio.get()) > 0) {
            has_pending_output = true;
        }
        has_pending_input = SSL_has_pending(ssl.get()) || BIO_ctrl_pending(SSL_get_rbio(ssl.get())) > 0;
    }

    Socket socket;
    Ssl ssl;
    Bio network_bio;
    engine::Mutex ssl_mutex;
    engine::Mutex recv_mutex;
    std::unique_ptr<char[]> recv_buffer;
    engine::Mutex send_mutex;
    std::vector<char> send_buffer;  // ciphertext taken from the pair but not sent yet
    std::atomic<bool> is_broken{false};
    std::atomic<bool> has_pending_input{false};
    std::atomic<bool> has_pending_output{false};
    ReadContextAccessor read_accessor;
    bool is_in_shutdown{false};
    std::atomic<int> ssl_usage_level{0};

private:
    struct IoSpace {
        size_t read_request{0};
        size_t write_guarantee{0};
    };

    IoSpace InputSpace() {
        const std::lock_guard lock(ssl_mutex);
        return IoSpace{
            static_cast<size_t>(BIO_ctrl_get_read_request(network_bio.get())),
            static_cast<size_t>(BIO_ctrl_get_write_guarantee(network_bio.get())),
        };
    }

    void SendPending(Deadline deadline) {
        for (;;) {
            if (send_buffer.empty()) {
                const std::lock_guard lock(ssl_mutex);
                const auto pending = BIO_ctrl_pending(network_bio.get());
                if (pending == 0) {
                    has_pending_output = false;
                    return;
                }
                send_buffer.resize(pending);
                const int read = BIO_read(network_bio.get(), send_buffer.data(), static_cast<int>(pending));
                if (read != static_cast<int>(pending)) {
                    // resize() filled the tail with zeroes; do not send that tail
                    send_buffer.clear();
                    is_broken = true;
                    throw TlsException("Failed to take TLS data out of the BIO pair");
                }
            }

            size_t sent = 0;
            try {
                sent = socket.SendAll(send_buffer.data(), send_buffer.size(), deadline);
            } catch (const IoInterrupted& ex) {
                send_buffer.erase(send_buffer.begin(), send_buffer.begin() + ex.BytesTransferred());
                throw;
            } catch (...) {
                is_broken = true;
                throw;
            }
            if (sent != send_buffer.size()) {
                is_broken = true;
                throw TlsException("Failed to send TLS data: connection closed by peer");
            }
            send_buffer.clear();
        }
    }
};

TlsWrapper::ReadContextAccessor::ReadContextAccessor(TlsWrapper::Impl& impl)
    : impl(impl)
{}

bool TlsWrapper::ReadContextAccessor::IsReady() const noexcept {
    if (!impl.ssl || impl.is_broken || impl.has_pending_input) {
        return true;
    }
    auto token = GetSocketReadAwaitableToken();
    return token.GetAwaitable(utils::impl::InternalTag{}).IsReady();
}

void TlsWrapper::ReadContextAccessor::TryAppendAwaiter(engine::impl::AwaiterPtr& awaiter, std::uintptr_t context) {
    if (!impl.ssl || impl.is_broken || impl.has_pending_input) {
        return;
    }

    auto token = GetSocketReadAwaitableToken();
    token.GetAwaitable(utils::impl::InternalTag{}).TryAppendAwaiter(awaiter, context);
}

engine::impl::AwaiterPtr TlsWrapper::ReadContextAccessor::RemoveAwaiter(
    engine::impl::Awaiter& awaiter,
    std::uintptr_t context
) noexcept {
    auto token = GetSocketReadAwaitableToken();
    return token.GetAwaitable(utils::impl::InternalTag{}).RemoveAwaiter(awaiter, context);
}

std::exception_ptr TlsWrapper::ReadContextAccessor::GetErrorResult() const noexcept {
    auto token = GetSocketReadAwaitableToken();
    return token.GetAwaitable(utils::impl::InternalTag{}).GetErrorResult();
}

engine::AwaitableToken TlsWrapper::ReadContextAccessor::GetSocketReadAwaitableToken() const noexcept {
    return impl.socket.GetReadableBase().GetAwaitableToken();
}

TlsWrapper::TlsWrapper(Socket&& socket)
    : impl_(std::move(socket))
{
    SetupContextAccessors();
}

TlsWrapper TlsWrapper::StartTlsClient(Socket&& socket, const std::string& server_name, Deadline deadline) {
    const auto context = crypto::SslCtx::CreateClientTlsContext(server_name);
    return StartTlsClient(std::move(socket), server_name, context, deadline);
}

TlsWrapper TlsWrapper::StartTlsClient(
    Socket&& socket,
    const std::string& server_name,
    const crypto::Certificate& cert,
    const crypto::PrivateKey& key,
    Deadline deadline,
    const std::vector<crypto::Certificate>& extra_cert_authorities
) {
    const auto context = crypto::SslCtx::CreateClientTlsContext(server_name, cert, key, extra_cert_authorities);
    return StartTlsClient(std::move(socket), server_name, context, deadline);
}

TlsWrapper TlsWrapper::StartTlsClient(
    Socket&& socket,
    const std::string& server_name,
    const crypto::SslCtx& context,
    Deadline deadline
) {
    TlsWrapper wrapper{std::move(socket)};
    wrapper.impl_->SetUp(context);
    wrapper.impl_->ClientConnect(server_name, deadline);
    return wrapper;
}

TlsWrapper TlsWrapper::StartTlsServer(Socket&& socket, const crypto::SslCtx& ctx, Deadline deadline) {
    TlsWrapper wrapper{std::move(socket)};
    wrapper.impl_->SetUp(ctx);
    wrapper.impl_->Handshake(
        [](SSL* ssl_ptr) { return SSL_accept(ssl_ptr); }, deadline, "Failed to set up server TLS wrapper"
    );

    UASSERT(wrapper.impl_->ssl);
    return wrapper;
}

TlsWrapper::~TlsWrapper() {
    UASSERT(impl_->ssl_usage_level == 0);
    if (!IsValid()) {
        return;
    }

    // socket will not be reused, attempt unidirectional shutdown
    impl_->ShutdownUnidirectional();
}

TlsWrapper::TlsWrapper(TlsWrapper&& other) noexcept : impl_(std::move(other.impl_)) {
    SetupContextAccessors();
}

void TlsWrapper::SetupContextAccessors() {
    // Cannot use raw Socket's accessor as some data might be already read into
    // a local buffer
    SetReadableAwaitableToken(engine::AwaitableToken{utils::impl::InternalTag{}, &impl_->read_accessor});

    engine::io::WritableBase& write_dir = impl_->socket;
    SetWritableAwaitableToken(write_dir.GetAwaitableToken());
}

bool TlsWrapper::IsValid() const { return impl_->ssl && !impl_->is_broken && !impl_->is_in_shutdown; }

bool TlsWrapper::WaitReadable(Deadline deadline) {
    impl_->CheckAlive();
    char buf = 0;
    return impl_->PerformSslIo(
        &SSL_peek_ex,
        &buf,
        1,
        impl::TransferMode::kOnce,
        InterruptAction::kPass,
        deadline,
        "WaitReadable"
    );
}

bool TlsWrapper::WaitWriteable(Deadline deadline) {
    impl_->CheckAlive();
    return impl_->socket.WaitWriteable(deadline);
}

size_t TlsWrapper::RecvSome(void* buf, size_t len, Deadline deadline) {
    impl_->CheckAlive();
    return impl_
        ->PerformSslIo(&SSL_read_ex, buf, len, impl::TransferMode::kOnce, InterruptAction::kPass, deadline, "RecvSome");
}

size_t TlsWrapper::RecvAll(void* buf, size_t len, Deadline deadline) {
    impl_->CheckAlive();
    return impl_
        ->PerformSslIo(&SSL_read_ex, buf, len, impl::TransferMode::kWhole, InterruptAction::kPass, deadline, "RecvAll");
}

std::optional<size_t> TlsWrapper::RecvNoblock(void* buf, size_t len) {
    impl_->CheckAlive();
    return impl_->PerformSslIoOptional(&SSL_read_ex, buf, len, "RecvNoblock");
}

size_t TlsWrapper::SendAll(const void* buf, size_t len, Deadline deadline) {
    impl_->CheckAlive();
    return impl_->PerformSslIo(
        &SSL_write_ex,
        const_cast<void*>(buf),  // NOLINT(cppcoreguidelines-pro-type-const-cast)
        len,
        impl::TransferMode::kWhole,
        InterruptAction::kFail,
        deadline,
        "SendAll"
    );
}

[[nodiscard]] size_t TlsWrapper::WriteAll(std::span<const IoData> list, Deadline deadline) {
    static constexpr std::size_t kBufSize = 4'096;
    std::byte buf[kBufSize];

    std::size_t sent_bytes = 0;
    std::size_t remaining_cap = kBufSize;
    auto fits_in_buf_begin = list.begin();
    for (auto it = fits_in_buf_begin; it != list.end(); ++it) {
        if (it->len > remaining_cap) {
            if (it - fits_in_buf_begin >= 2) {
                for (auto* ins_pos = buf; fits_in_buf_begin != it; ++fits_in_buf_begin) {
                    ins_pos = std::copy_n(
                        static_cast<const std::byte*>(fits_in_buf_begin->data),
                        fits_in_buf_begin->len,
                        ins_pos
                    );
                }
                sent_bytes += SendAll(buf, kBufSize - remaining_cap, deadline);
            } else if (fits_in_buf_begin != it) {
                sent_bytes += SendAll(fits_in_buf_begin->data, fits_in_buf_begin->len, deadline);
                fits_in_buf_begin = it;
            }

            remaining_cap = kBufSize;
            if (it->len < remaining_cap) {
                remaining_cap -= it->len;
            } else {
                sent_bytes += SendAll(it->data, it->len, deadline);
                ++fits_in_buf_begin;
            }

        } else {
            remaining_cap -= it->len;
        }
    }

    auto ins_pos = buf;
    for (auto ins_it = fits_in_buf_begin; ins_it != list.end(); ++ins_it) {
        ins_pos = std::copy_n(static_cast<const std::byte*>(ins_it->data), ins_it->len, ins_pos);
    }
    sent_bytes += SendAll(buf, kBufSize - remaining_cap, deadline);

    return sent_bytes;
}

Socket TlsWrapper::StopTls(Deadline deadline) {
    if (impl_->ssl) {
        impl_->is_in_shutdown = true;
        if (!impl_->is_broken) {
            int shutdown_ret = 0;
            while (shutdown_ret != 1) {
                int ssl_error = SSL_ERROR_NONE;
                {
                    const std::lock_guard lock(impl_->ssl_mutex);
                    impl_->CheckAlive();
                    shutdown_ret = SSL_shutdown(impl_->ssl.get());
                    if (shutdown_ret < 0) {
                        ssl_error = SSL_get_error(impl_->ssl.get(), shutdown_ret);
                        switch (ssl_error) {
                            // this is fine
                            case SSL_ERROR_WANT_READ:
                            case SSL_ERROR_WANT_WRITE:
                                break;

                            // connection breaking errors
                            case SSL_ERROR_SYSCALL:  // EOF if we didn't throw, see BUGS in man
                            case SSL_ERROR_SSL:      // protocol error, socket is in unknown state
                                impl_->is_broken = true;
                                impl_->socket.Close();
                                shutdown_ret = 1;
                                break;

                            // there should not be anything else
                            default:
                                UINVARIANT(false, fmt::format("Unexpected SSL_ERROR: {}", ssl_error));
                        }
                    }
                    impl_->UpdatePending();
                }
                if (impl_->is_broken) {
                    break;
                }
                impl_->SendFromBio(deadline, /*required=*/true);
                if (ssl_error == SSL_ERROR_WANT_READ) {
                    impl_->RecvToBio(deadline, /*wait=*/true);
                }
            }
        }
        impl_->ssl.reset();
    }
    return std::move(impl_->socket);
}

int TlsWrapper::GetRawFd() { return impl_->socket.Fd(); }

}  // namespace engine::io

USERVER_NAMESPACE_END
