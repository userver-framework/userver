#include <userver/engine/io/tls_wrapper.hpp>

#include <boost/stacktrace/stacktrace.hpp>
#include <exception>
#include <memory>

#include <fmt/format.h>
#include <openssl/bio.h>
#include <openssl/ssl.h>

#include <userver/crypto/openssl.hpp>
#include <userver/engine/io/exception.hpp>
#include <userver/logging/log.hpp>
#include <userver/utils/assert.hpp>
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

#if OPENSSL_VERSION_NUMBER >= 0x010100000L
struct BioMethodDeleter {
    void operator()(BIO_METHOD* biom) { BIO_meth_free(biom); }
};
using BioMethod = std::unique_ptr<BIO_METHOD, BioMethodDeleter>;
#else
void* BIO_get_data(BIO* bio) { return bio->ptr; }
void BIO_set_data(BIO* bio, void* data) { bio->ptr = data; }
void BIO_set_init(BIO* bio, int init) { bio->init = init; }
void BIO_set_shutdown(BIO* bio, int shutdown) { bio->shutdown = shutdown; }
#endif

constexpr const char* kBioMethodName = "userver-socket";

struct SocketBioData {
    explicit SocketBioData(Socket&& socket)
        : socket(std::move(socket))
    {
        if (!this->socket) {
            throw TlsException("Cannot use an invalid socket for TLS");
        }
    }

    Socket socket;
    Deadline current_deadline;
    std::exception_ptr last_exception;
};

int SocketBioWriteEx(BIO* bio, const char* data, size_t len, size_t* bytes_written) noexcept {
    auto* bio_data = static_cast<SocketBioData*>(BIO_get_data(bio));
    UASSERT(bio_data);
    UASSERT(bytes_written);

    try {
        *bytes_written = bio_data->socket.SendAll(data, len, bio_data->current_deadline);
        BIO_clear_retry_flags(bio);
        if (bio_data->last_exception) {
            bio_data->last_exception = {};
        }
        if (*bytes_written) {
            return 1;  // success
        }
    } catch (const engine::io::IoInterrupted& ex) {
        *bytes_written = ex.BytesTransferred();
        BIO_set_retry_write(bio);
        bio_data->last_exception = std::current_exception();
    } catch (...) {
        bio_data->last_exception = std::current_exception();
    }
    return 0;
}

int SocketBioReadEx(BIO* bio, char* data, size_t len, size_t* bytes_read) noexcept {
    auto* bio_data = static_cast<SocketBioData*>(BIO_get_data(bio));
    UASSERT(bio_data);
    UASSERT(bytes_read);

    try {
        *bytes_read = bio_data->socket.RecvSome(data, len, bio_data->current_deadline);
        BIO_clear_retry_flags(bio);
        if (bio_data->last_exception) {
            bio_data->last_exception = {};
        }
        if (*bytes_read) {
            return 1;  // success
        }
    } catch (const engine::io::IoInterrupted&) {
        BIO_set_retry_read(bio);
        bio_data->last_exception = std::current_exception();
    } catch (...) {
        bio_data->last_exception = std::current_exception();
    }
    return 0;
}

long SocketBioControl(BIO*, int cmd, long, void*) noexcept {
    if (cmd == BIO_CTRL_FLUSH) {
        // ignore for Socket
        return 1;
    }
    return 0;
}

#if OPENSSL_VERSION_NUMBER >= 0x010100000L
int SocketBioCreate(BIO* bio) noexcept {
    UASSERT(bio);
    return 1;
}

const BIO_METHOD* GetSocketBioMethod() {
    static const auto kMethod = []() -> BioMethod {
        BioMethod method{BIO_meth_new(BIO_get_new_index() | BIO_TYPE_SOURCE_SINK, kBioMethodName)};
        if (!method) {
            return {};
        }
        if (1 != BIO_meth_set_write_ex(method.get(), &SocketBioWriteEx)) {
            return {};
        }
        if (1 != BIO_meth_set_read_ex(method.get(), &SocketBioReadEx)) {
            return {};
        }
        if (1 != BIO_meth_set_ctrl(method.get(), &SocketBioControl)) {
            return {};
        }
        // should be defined to prevent setting bio->init in BIO_new
        if (1 != BIO_meth_set_create(method.get(), &SocketBioCreate)) {
            return {};
        }
        return method;
    }();
    return kMethod.get();
}
#else
int SocketBioRead(BIO* bio, char* data, int len) {
    UASSERT(len >= 0);
    size_t bytes_read = 0;
    if (1 != SocketBioReadEx(bio, data, len, &bytes_read)) {
        return -1;
    }
    return bytes_read;
}

int SocketBioWrite(BIO* bio, const char* data, int len) {
    UASSERT(len >= 0);
    size_t bytes_written = 0;
    if (1 != SocketBioWriteEx(bio, data, len, &bytes_written)) {
        return -1;
    }
    return bytes_written;
}

BIO_METHOD* GetSocketBioMethod() {
    static const auto kMethod = []() -> BIO_METHOD {
        BIO_METHOD method{};
        method.type = BIO_TYPE_SOURCE_SINK;
        method.name = kBioMethodName;
        method.bread = &SocketBioRead;
        method.bwrite = &SocketBioWrite;
        method.ctrl = &SocketBioControl;
        return method;
    }();
    // not actually modified, required by openssl1.0 BIO_new
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
    return const_cast<BIO_METHOD*>(&kMethod);
}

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
        : bio_data(std::move(socket)),
          read_accessor(*this)
    {}

    Impl(Impl&& other) noexcept
        : bio_data(std::move(other.bio_data)),
          ssl(std::move(other.ssl)),
          read_accessor(*this),
          is_in_shutdown(other.is_in_shutdown) {
        UASSERT(ssl);
        UASSERT(SSL_get_rbio(ssl.get()) == SSL_get_wbio(ssl.get()));
        SyncBioData(SSL_get_rbio(ssl.get()), &other.bio_data);
    }

    void SetUp(const crypto::SslCtx& ssl_ctx) {
        Bio socket_bio{BIO_new(GetSocketBioMethod())};
        if (!socket_bio) {
            throw TlsException(crypto::FormatSslError("Failed to set up TLS wrapper: BIO_new"));
        }
        BIO_set_shutdown(socket_bio.get(), 0);
        SyncBioData(socket_bio.get(), nullptr);
        BIO_set_init(socket_bio.get(), 1);

        ssl.reset(SSL_new(static_cast<SSL_CTX*>(ssl_ctx.GetRawSslCtx())));
        if (!ssl) {
            throw TlsException(crypto::FormatSslError("Failed to set up TLS wrapper: SSL_new"));
        }
#if OPENSSL_VERSION_NUMBER < 0x010100000L
        ssl->s3->flags |= SSL3_FLAGS_NO_RENEGOTIATE_CIPHERS;
#endif
        SSL_set_bio(ssl.get(), socket_bio.get(), socket_bio.get());
        [[maybe_unused]] const auto* disowned_bio = socket_bio.release();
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

        bio_data.current_deadline = deadline;

        auto ret = SSL_connect(ssl.get());
        if (1 != ret) {
            if (bio_data.last_exception) {
                std::rethrow_exception(bio_data.last_exception);
            }

            throw TlsException(crypto::FormatSslError(
                fmt::format("Failed to set up client TLS wrapper ({})", SSL_get_error(ssl.get(), ret))
            ));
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
        size_t chunk_size = 0;

        bio_data.current_deadline = Deadline::Passed();

        const int io_ret = io_func(ssl.get(), begin, end - begin, &chunk_size);
        if (io_ret == 1) {
            return chunk_size;
        }

        const int ssl_error = SSL_get_error(ssl.get(), io_ret);
        switch (ssl_error) {
            case SSL_ERROR_WANT_READ:
            case SSL_ERROR_WANT_WRITE:
                return std::nullopt;

            case SSL_ERROR_ZERO_RETURN:
                return 0;

            case SSL_ERROR_SYSCALL:
            case SSL_ERROR_SSL:
                ssl.reset();
                [[fallthrough]];

            default:
                throw TlsException(crypto::FormatSslError(std::string{context} + " failed"));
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

        /* TODO
        UASSERT_MSG(
            ssl_usage_level == 0,
            "You may not use SSL sockets concurrently from multiple coroutines");
            */
#ifndef NDEBUG
        ssl_usage_level++;
        const utils::FastScopeGuard ssl_usage_guard([this]() noexcept { --ssl_usage_level; });
#endif

        bio_data.current_deadline = deadline;

        char* const begin = static_cast<char*>(buf);
        char* const end = begin + len;
        char* pos = begin;
        while (pos < end && ssl && !(SSL_get_shutdown(ssl.get()) & SSL_RECEIVED_SHUTDOWN)) {
            size_t chunk_size = 0;
            const int io_ret = io_func(ssl.get(), pos, end - pos, &chunk_size);
            int ssl_error = SSL_ERROR_NONE;
            if (io_ret == 1) {
                pos += chunk_size;
                if (mode != impl::TransferMode::kWhole) {
                    break;
                }
            } else {
                ssl_error = SSL_get_error(ssl.get(), io_ret);
                switch (ssl_error) {
                    // timeout, cancel, EOF, or just a spurious wakeup
                    case SSL_ERROR_WANT_READ:
                    case SSL_ERROR_WANT_WRITE:
                    case SSL_ERROR_ZERO_RETURN:
                        break;

                    // connection breaking errors
                    case SSL_ERROR_SYSCALL:
                    case SSL_ERROR_SSL:
                        ssl.reset();
                        break;

                    // there should not be anything else
                    default:
                        UINVARIANT(false, fmt::format("Unexpected SSL_ERROR: {}", ssl_error));
                }
                if (bio_data.last_exception) {
                    if (interrupt_action == InterruptAction::kFail) {
                        // Sometimes (when writing) we must either retry the io_func with
                        // the same arguments or fail the channel completely. To avoid
                        // stalling, we do the latter.
                        ssl.reset();
                    }
                    std::rethrow_exception(bio_data.last_exception);
                }
                if (!ssl) {
                    // openssl breakage
                    throw TlsException(crypto::FormatSslError(std::string{context} + " failed"));
                }
            }
        }
        return pos - begin;
    }

    void CheckAlive() const {
        if (!ssl) {
            throw TlsException("SSL connection is broken");
        }
    }

    SocketBioData bio_data;
    Ssl ssl;
    ReadContextAccessor read_accessor;
    bool is_in_shutdown{false};
    std::atomic<int> ssl_usage_level{0};

private:
    void SyncBioData(BIO* bio, [[maybe_unused]] SocketBioData* old_data) noexcept {
        UASSERT(BIO_get_data(bio) == old_data);
        BIO_set_data(bio, &bio_data);
    }
};

TlsWrapper::ReadContextAccessor::ReadContextAccessor(TlsWrapper::Impl& impl)
    : impl(impl)
{}

bool TlsWrapper::ReadContextAccessor::IsReady() const noexcept {
    auto* ssl = impl.ssl.get();
    if (!ssl || SSL_has_pending(ssl)) {
        return true;
    }
    auto token = GetSocketReadAwaitableToken();
    return token.GetAwaitable(utils::impl::InternalTag{}).IsReady();
}

void TlsWrapper::ReadContextAccessor::TryAppendAwaiter(engine::impl::AwaiterPtr& awaiter, std::uintptr_t context) {
    auto* ssl = impl.ssl.get();
    if (!ssl || SSL_has_pending(ssl)) {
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
    return impl.bio_data.socket.GetReadableBase().GetAwaitableToken();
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
    wrapper.impl_->bio_data.current_deadline = deadline;

    auto ret = SSL_accept(wrapper.impl_->ssl.get());
    if (1 != ret) {
        if (wrapper.impl_->bio_data.last_exception) {
            std::rethrow_exception(wrapper.impl_->bio_data.last_exception);
        }

        throw TlsException(crypto::FormatSslError(
            fmt::format("Failed to set up server TLS wrapper ({})", SSL_get_error(wrapper.impl_->ssl.get(), ret))
        ));
    }

    UASSERT(wrapper.impl_->ssl);
    return wrapper;
}

TlsWrapper::~TlsWrapper() {
    UASSERT(impl_->ssl_usage_level == 0);
    if (!IsValid()) {
        return;
    }

    // socket will not be reused, attempt unidirectional shutdown
    SSL_shutdown(impl_->ssl.get());
}

TlsWrapper::TlsWrapper(TlsWrapper&& other) noexcept : impl_(std::move(other.impl_)) {
    SetupContextAccessors();
}

void TlsWrapper::SetupContextAccessors() {
    // Cannot use raw Socket's accessor as some data might be already read into
    // a local buffer
    SetReadableAwaitableToken(engine::AwaitableToken{utils::impl::InternalTag{}, &impl_->read_accessor});

    engine::io::WritableBase& write_dir = impl_->bio_data.socket;
    SetWritableAwaitableToken(write_dir.GetAwaitableToken());
}

bool TlsWrapper::IsValid() const { return impl_->ssl && !impl_->is_in_shutdown; }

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
    return impl_->bio_data.socket.WaitWriteable(deadline);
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
        impl_->bio_data.current_deadline = deadline;
        int shutdown_ret = 0;
        while (shutdown_ret != 1) {
            shutdown_ret = SSL_shutdown(impl_->ssl.get());
            if (shutdown_ret < 0) {
                const int ssl_error = SSL_get_error(impl_->ssl.get(), shutdown_ret);
                switch (ssl_error) {
                    // this is fine
                    case SSL_ERROR_WANT_READ:
                    case SSL_ERROR_WANT_WRITE:
                        break;

                    // connection breaking errors
                    case SSL_ERROR_SYSCALL:  // EOF if we didn't throw, see BUGS in man
                    case SSL_ERROR_SSL:      // protocol error, socket is in unknown state
                        impl_->bio_data.socket.Close();
                        shutdown_ret = 1;
                        break;

                    // there should not be anything else
                    default:
                        UINVARIANT(false, fmt::format("Unexpected SSL_ERROR: {}", ssl_error));
                }
                if (impl_->bio_data.last_exception) {
                    std::rethrow_exception(impl_->bio_data.last_exception);
                }
            }
        }
        impl_->ssl.reset();
    }
    return std::move(impl_->bio_data.socket);
}

int TlsWrapper::GetRawFd() { return impl_->bio_data.socket.Fd(); }

}  // namespace engine::io

USERVER_NAMESPACE_END
