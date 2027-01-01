#include <clients/http/request_state.hpp>

#include <algorithm>
#include <chrono>
#include <optional>
#include <ranges>
#include <string_view>

#include <cryptopp/osrng.h>
#include <fmt/chrono.h>
#include <fmt/format.h>
#include <fmt/ranges.h>
#include <openssl/asn1.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <curl-ev/easy.hpp>
#include <curl-ev/error_code.hpp>
#include <curl-ev/url.hpp>
#include <userver/baggage/baggage_manager.hpp>
#include <userver/clients/dns/resolver.hpp>
#include <userver/clients/http/connect_to.hpp>
#include <userver/clients/http/websocket_response.hpp>
#include <userver/engine/async.hpp>
#include <userver/http/common_headers.hpp>
#include <userver/http/url.hpp>
#include <userver/server/request/task_inherited_data.hpp>
#include <userver/utils/algo.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/async.hpp>
#include <userver/utils/encoding/hex.hpp>
#include <userver/utils/from_string.hpp>
#include <userver/utils/overloaded.hpp>
#include <userver/utils/rand.hpp>
#include <userver/utils/text_light.hpp>
#include <userver/utils/zstring_view.hpp>

USERVER_NAMESPACE_BEGIN

namespace clients::http {

namespace {
namespace nolint {
// NOLINT(bugprone-forward-declaration-namespace) due to CryptoPP::Source
using UnusedConfigSourceFwd = dynamic_config::Source&;
}  // namespace nolint

/// Default timeout
constexpr auto kDefaultTimeout = std::chrono::milliseconds{100};
/// Maximum number of redirects
constexpr long kMaxRedirectCount = 10;
/// Max power value for exponential backoff algorithm
constexpr int kEBMaxPower = 5;
/// Base time for exponential backoff algorithm
constexpr auto kEBBaseTime = std::chrono::milliseconds{25};
/// Least http code that we treat as bad for exponential backoff algorithm
constexpr Status kLeastBadHttpCodeForEB{500};
/// Least http code the the downstream service can use to report propagated
/// deadline expiration
constexpr Status kLeastHttpCodeForDeadlineExpired{400};

constexpr Status kFakeHttpErrorCode{599};

constexpr utils::TrivialBiMap kTestsuiteActions = [](auto selector) {
    return selector()
        .Case("timeout", curl::errc::EasyErrorCode::kOperationTimedout)
        .Case("network", curl::errc::EasyErrorCode::kCouldNotConnect);
};

constexpr std::string_view kTestsuiteSupportedErrorsKey = "X-Testsuite-Supported-Errors";

std::string_view GetTestsuiteSupportedErrors() {
    static_assert(kTestsuiteActions.size() == 2, "Fix the below line");
    return "network,timeout";
}

std::error_code TestsuiteResponseHook(Status status_code, const Headers& headers, tracing::Span& span) {
    if (status_code == kFakeHttpErrorCode) {
        const auto it = headers.find(std::string_view{"X-Testsuite-Error"});

        if (headers.end() != it) {
            LOG_INFO()
                << "Mockserver faked error of type " << it->second << tracing::impl::LogSpanAsLastNoCurrent{span};

            const auto opt_value = kTestsuiteActions.TryFindByFirst(it->second);
            if (opt_value) {
                return std::error_code{*opt_value};
            }

            utils::AbortWithStacktrace(fmt::format(
                "Unsupported mockserver protocol X-Testsuite-Error header value: {}. "
                "Try to update submodules and recompile project first. If it does "
                "not help please contact testsuite support team.",
                it->second
            ));
        }
    }
    return {};
}

bool IsSetCookie(std::string_view key) noexcept {
    const utils::StrIcaseEqual equal;
    return equal(key, USERVER_NAMESPACE::http::headers::kSetCookie);
}

// Not a strict check, but OK for non-header line check
bool IsHttpStatusLineStart(std::string_view str) noexcept { return str.starts_with("HTTP/"); }

std::string ToString(HttpMethod method) { return std::string{ToStringView(method)}; }

std::size_t RfindNotSpace(std::string_view str) noexcept { return str.find_last_not_of(" \t\r\n"); }

std::string_view SkipSpaceTab(std::string_view str) noexcept {
    const auto pos = str.find_first_not_of(" \t");
    return str.substr(pos == std::string_view::npos ? str.size() : pos);
}

std::exception_ptr PrepareDeadlinePassedException(std::string_view url, LocalStats stats) {
    return std::make_exception_ptr(CancelException(
        fmt::format("Timeout happened (deadline propagation), url: {}", url),
        stats,
        ErrorKind::kDeadlinePropagation
    ));
}

bool IsPrefix(std::string_view url, const std::vector<std::string>& prefixes) {
    return std::ranges::any_of(prefixes, [&url](const std::string& prefix) { return url.starts_with(prefix); });
}

class MaybeOwnedUrl final {
public:
    MaybeOwnedUrl(const std::string& proxy_url, curl::easy& easy) {
        if (!proxy_url.empty()) {
            url_if_with_proxy_.emplace();

            std::error_code ec;
            url_if_with_proxy_->SetDefaultSchemeUrl(proxy_url.c_str(), ec);
            if (ec) {
                throw BadArgumentException(ec, "Bad proxy URL", proxy_url, {});
            }

            url_ptr_ = &*url_if_with_proxy_;
        } else {
            url_ptr_ = &easy.get_easy_url();
        }
    }
    MaybeOwnedUrl(const MaybeOwnedUrl&) = delete;
    MaybeOwnedUrl(MaybeOwnedUrl&&) = delete;

    const curl::url& Get() const {
        UASSERT(url_ptr_);
        return *url_ptr_;
    }

private:
    std::optional<curl::url> url_if_with_proxy_;
    const curl::url* url_ptr_{nullptr};
};

// Instance-wide password used to avoid passing unencrypted keys
[[maybe_unused]] const std::string& GetPkeyPassword() {
    static const std::string kPassword = [] {
        CryptoPP::DefaultAutoSeededRNG prng;
        std::string random_bytes;
        random_bytes.resize(32);
        // password should not contain '\0' (cURL only accepts C-style strings)
        while (random_bytes.find('\0') != std::string::npos) {
            static_assert(sizeof(std::string::value_type) == 1, "string does not consist of bytes");
            prng.GenerateBlock(reinterpret_cast<unsigned char*>(random_bytes.data()), random_bytes.size());
        }
        return random_bytes;
    }();
    return kPassword;
}

// Type-dependent implementations to avoid alternate branch instantiation
// (tries to use deleted methods otherwise).
template <typename Easy>
void ModernCaImpl(Easy& easy, crypto::Certificate&& cert) {
    static_assert(Easy::is_set_ca_info_blob_available, "Modern implementation called in legacy env");
    auto cert_pem = cert.GetPemString();
    UINVARIANT(cert_pem, "Could not serialize certificate");
    easy.set_ca_info_blob_copy(*cert_pem);
}

template <typename Easy>
void ModernClientKeyCertImpl(Easy& easy, crypto::PrivateKey&& pkey, crypto::Certificate&& cert) {
    static_assert(
        Easy::is_set_ssl_cert_blob_available && Easy::is_set_ssl_key_blob_available,
        "Modern implementation called in legacy env"
    );
    auto cert_pem = cert.GetPemString();
    UINVARIANT(cert_pem, "Could not serialize certificate");
    easy.set_ssl_cert_blob_copy(*cert_pem);
    easy.set_ssl_cert_type("PEM");
    auto key_pem = pkey.GetPemString(GetPkeyPassword());
    UINVARIANT(key_pem, "Could not serialize private key");
    easy.set_ssl_key_blob_copy(*key_pem);
    easy.set_ssl_key_passwd(GetPkeyPassword());
    easy.set_ssl_key_type("PEM");
}

bool IsHttp11WithCompleteBody(const std::shared_ptr<Response> response) {
    constexpr auto kConnectionTokenClose = "close";

    if (response->status_code() == Status::kInvalid) {
        return false;
    }

    const auto& headers = response->headers();

    const auto connection_token = utils::FindOrDefault(headers, USERVER_NAMESPACE::http::headers::kConnection, "");
    if (connection_token != kConnectionTokenClose) {
        return false;
    }

    const auto* content_length = utils::FindOrNullptr(headers, USERVER_NAMESPACE::http::headers::kContentLength);
    // complete body check needs only in case of receiving `Content-Length` in a pair of `Connection: close`
    return !content_length || utils::FromString<size_t>(*content_length) == response->body_view().size();
}

}  // namespace

RequestState::RequestState(
    impl::EasyWrapper&& wrapper,
    RequestStats&& req_stats,
    DestinationStatistics& dest_stats,
    clients::dns::Resolver* resolver,
    const tracing::TracingManagerBase& tracing_manager
)
    : easy_(std::move(wrapper)),
      stats_(std::move(req_stats)),
      dest_stats_(dest_stats),
      original_timeout_(kDefaultTimeout),
      remote_timeout_(original_timeout_),
      tracing_manager_{tracing_manager},
      is_cancelled_(false),
      errorbuffer_(),
      resolver_{resolver}
{
    // Libcurl calls sigaction(2)  way too frequently unless this option is used.
    easy().set_no_signal(true);
    easy().set_error_buffer(errorbuffer_.data());

    // define header function
    easy().set_header_function(&RequestState::OnHeader);
    easy().set_header_data(this);

    // set autodecoding
    static const bool kCurlSupportsZstd = [] {
#ifdef CURL_VERSION_ZSTD
        return curl_version_info(curl::native::CURLVERSION_NOW)->features & CURL_VERSION_ZSTD;
#else
        return false;
#endif
    }();

    if (kCurlSupportsZstd) {
        easy().set_accept_encoding("zstd,gzip,deflate,identity");
    } else {
        easy().set_accept_encoding("gzip,deflate,identity");
    }

    // Even if proxy is an empty string we should set it, because empty proxy
    // for CURL disables the use of *_proxy env variables.
    easy().set_proxy("");

    RequestCompleted();
}

RequestState::~RequestState() {
    std::error_code ec;
    easy().set_error_buffer(nullptr, ec);
    UASSERT(!ec);
}

void RequestState::follow_redirects(bool follow) {
    easy().set_follow_location(follow);
    follow_redirects_ = follow;
    easy().set_post_redir(static_cast<long>(follow));
    if (follow) {
        easy().set_max_redirs(kMaxRedirectCount);
        // Request::url() rejects initial FTP and FTPS URLs, but by default libcurl follows redirects to
        // ftp:// and ftps:// (and to most other schemes before 7.65.2).
        easy().set_redir_protocols(CURLPROTO_HTTP | CURLPROTO_HTTPS);
    }
}

void RequestState::verify(bool verify) {
    easy().set_ssl_verify_host(verify);
    easy().set_ssl_verify_peer(verify);
}

void RequestState::ca_info(utils::zstring_view file_path) { easy().set_ca_info(file_path.c_str()); }

void RequestState::ca(crypto::Certificate cert) {
    UINVARIANT(cert, "No certificate");
    if constexpr (curl::easy::is_set_ca_info_blob_available) {
        ModernCaImpl(easy(), std::move(cert));
    } else {
        // Legacy non-portable way, broken since 7.87.0
        ca_ = std::move(cert);
        easy().set_ssl_ctx_function(&RequestState::OnCertificateRequest);
        easy().set_ssl_ctx_data(this);
    }
}

void RequestState::crl_file(utils::zstring_view file_path) { easy().set_crl_file(file_path.c_str()); }

void RequestState::client_key_cert(crypto::PrivateKey pkey, crypto::Certificate cert) {
    UINVARIANT(pkey, "No private key");
    UINVARIANT(cert, "No certificate");

    if constexpr (curl::easy::is_set_ssl_cert_blob_available && curl::easy::is_set_ssl_key_blob_available) {
        ModernClientKeyCertImpl(easy(), std::move(pkey), std::move(cert));
    } else {
        // Legacy non-portable way, broken since 7.84.0
        pkey_ = std::move(pkey);
        cert_ = std::move(cert);

        // FIXME: until cURL 7.71 there is no sane way to pass TLS keys from memory.
        // Because of this, we provide our own callback. As a consequence, cURL has
        // no knowledge of the key used and may reuse this connection for a request
        // with a different key or without one.
        // To avoid this until we can upgrade we set the EGD socket option to
        // an unusable certificate-specific value. This option should have no effect
        // on systems targeted by userver anyway but it is accounted when checking
        // cached connection eligibility which is exactly what we need.

        // must be larger than sizeof(sockaddr_un::sun_path)
        static constexpr size_t kCertIdLength = 255;

        // backwards incompatibility
#if OPENSSL_VERSION_NUMBER >= 0x010100000L
        const
#endif
            ASN1_BIT_STRING* cert_sig = nullptr;
        X509_get0_signature(&cert_sig, nullptr, cert_.GetNative());
        UINVARIANT(cert_sig, "Cannot get X509 certificate signature");

#if OPENSSL_VERSION_NUMBER >= 0x010100000L
        const auto* cert_sig_data = ASN1_STRING_get0_data(cert_sig);
#else
        const auto* cert_sig_data = ASN1_STRING_data(cert_sig);
#endif

        std::string cert_id;
        cert_id.reserve(kCertIdLength);
        utils::encoding::ToHex(
            std::string_view{
                reinterpret_cast<const char*>(cert_sig_data),
                std::min<size_t>(ASN1_STRING_length(cert_sig), kCertIdLength / 2)
            },
            cert_id
        );
        cert_id.resize(kCertIdLength, '=');
        easy().set_egd_socket(cert_id);

        easy().set_ssl_ctx_function(&RequestState::OnCertificateRequest);
        easy().set_ssl_ctx_data(this);
    }
}

void RequestState::http_version(curl::easy::http_version_t version) { easy().set_http_version(version); }

void RequestState::set_timeout(long timeout_ms) {
    original_timeout_ = std::chrono::milliseconds{timeout_ms};
    remote_timeout_ = original_timeout_;
}

void RequestState::retry(short retries, bool on_fails) {
    retry_.retries = retries;
    retry_.current = 1;
    retry_.on_fails = on_fails;
}

void RequestState::unix_socket_path(utils::zstring_view path) { easy().set_unix_socket_path(path); }

void RequestState::connect_to(const ConnectTo& connect_to) {
    curl::native::curl_slist* ptr = connect_to.GetUnderlying();
    if (ptr) {
        easy().set_connect_to(ptr);
    }
}

void RequestState::proxy(utils::zstring_view value) {
    proxy_url_ = value;
    easy().set_proxy(value);
}

bool RequestState::IsProxySet() const { return proxy_url_.has_value(); }

void RequestState::proxy_auth_type(curl::easy::proxyauth_t value) { easy().set_proxy_auth(value); }

void RequestState::http_auth_type(
    curl::easy::httpauth_t value,
    bool auth_only,
    utils::zstring_view user,
    utils::zstring_view password
) {
    easy().set_http_auth(value, auth_only);
    easy().set_user(user.c_str());
    easy().set_password(password.c_str());
}

void RequestState::Cancel() {
    // We can not call `retry_.timer.reset();` here because of data race
    is_cancelled_ = true;
    easy().cancel();
}

void RequestState::SetDestinationMetricNameAuto(std::string destination) {
    destination_metric_name_ = std::move(destination);
}

void RequestState::SetDestinationMetricName(const std::string& destination) {
    dest_req_stats_ = dest_stats_.GetStatisticsForDestination(destination);
    sharded_dest_req_stats_ = dest_stats_.GetShardedStatisticsForDestination(destination);
}

void RequestState::SetTestsuiteConfig(const std::shared_ptr<const TestsuiteConfig>& config) {
    testsuite_config_ = config;
}

void RequestState::SetAllowedUrlsExtra(const std::vector<std::string>& urls) { allowed_urls_extra_ = urls; }

void RequestState::DisableReplyDecoding() { easy().set_accept_encoding(nullptr); }

void RequestState::SetCancellationPolicy(CancellationPolicy cp) { cancellation_policy_ = cp; }

CancellationPolicy RequestState::GetCancellationPolicy() const { return cancellation_policy_; }

void RequestState::SetDeadlinePropagationConfig(const DeadlinePropagationConfig& deadline_propagation_config) {
    deadline_propagation_config_ = deadline_propagation_config;
}

size_t RequestState::OnHeader(void* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* self = static_cast<RequestState*>(userdata);
    UASSERT(self);
    const std::string_view header{static_cast<char*>(ptr), size * nmemb};
    if (self) {
        self->ParseHeader(header);
        if (self->redirect_url_userinfo_rejected_) {
            return 0;
        }
    }
    return header.size();
}

curl::native::CURLcode RequestState::OnCertificateRequest(void* /*curl*/, void* sslctx, void* userdata) noexcept {
    auto* ssl = static_cast<SSL_CTX*>(sslctx);
    auto* self = static_cast<RequestState*>(userdata);

    if (!self) {
        return curl::native::CURLcode::CURLE_ABORTED_BY_CALLBACK;
    }

    if (self->ca_) {
        auto* store = SSL_CTX_get_cert_store(ssl);
        if (1 != X509_STORE_add_cert(store, self->ca_.GetNative())) {
            LOG_ERROR() << crypto::FormatSslError("Failed to set up server TLS wrapper: X509_STORE_add_cert");
            return curl::native::CURLcode::CURLE_SSL_CERTPROBLEM;
        }
    }

    if (self->cert_) {
        if (::SSL_CTX_use_certificate(ssl, self->cert_.GetNative()) != 1) {
            LOG_ERROR() << crypto::FormatSslError("Failed to set up server TLS wrapper: SSL_CTX_use_certificate");
            return curl::native::CURLcode::CURLE_SSL_CERTPROBLEM;
        }
    }

    if (self->pkey_) {
        if (::SSL_CTX_use_PrivateKey(ssl, self->pkey_.GetNative()) != 1) {
            LOG_ERROR() << crypto::FormatSslError("Failed to set up server TLS wrapper: SSL_CTX_use_PrivateKey");
            return curl::native::CURLcode::CURLE_SSL_CERTPROBLEM;
        }
    }

    return curl::native::CURLcode::CURLE_OK;
}

void RequestState::OnCompleted(std::shared_ptr<RequestState> holder, std::error_code err) {
    UASSERT(holder);
    UASSERT(holder->span_storage_);
    auto& span = holder->span_storage_->Get();
    auto& easy = holder->easy();

    LOG_TRACE() << "OnCompleted status_code=" << static_cast<int>(holder->response()->status_code()) << " err=" << err;

    if (holder->response()->status_code() == Status::kInvalid && !err) {
        // We haven't received the full set of headers, the response is truncated
        err = std::error_code(curl::errc::EasyErrorCode::kRecvError);

        holder->response()->SetStatusCode(Status::kInternalServerError);
    }

    const auto status_code = static_cast<Status>(easy.get_response_code());

    // TODO don't swallow errors, report them to StreamedResponse
    auto* stream_data = std::get_if<StreamData>(&holder->data_);
    if (stream_data && !stream_data->headers_promise_set.exchange(true)) {
        LOG_DEBUG() << "Stream API, status code is set (with body)";
        if (!err) {
            // The user may read the status code right after set_value().
            holder->response()->SetStatusCode(status_code);
            stream_data->headers_promise.set_value();
        } else {
            // The task will wake up and may reuse RequestState.
            auto promise = std::move(stream_data->headers_promise);
            promise.set_exception(holder->PrepareException(err));
        }
    }

    holder->CheckResponseDeadline(err, status_code);

    if (err && std::get_if<WebSocketHandshakeData>(&holder->data_) &&
        err == std::error_code(curl::errc::EasyErrorCode::kHttpReturnedError) && status_code != Status::kInvalid)
    {
        // curl expects 101 for WebSocket, treats other statuses as error.
        // Ignore error if got complete HTTP response (e.g. 401, 403).
        err = {};
    }

    if (holder->testsuite_config_ && !err) {
        const auto& headers = holder->response()->headers();
        err = TestsuiteResponseHook(status_code, headers, span);
    }

    if (holder->is_incomplete_tls_connection_close_expected_.load(std::memory_order_acquire) && !stream_data &&
        IsHttp11WithCompleteBody(holder->response()))
    {
        // The response says "HTTP/1.1", the full body is read.
        // It's a transport error, but not a HTTP request/respose error.
        err = {};
    }

    holder->AccountResponse(err);
    const auto sockets = easy.get_num_connects();
    holder->WithRequestStats([sockets](RequestStats& stats) { stats.AccountOpenSockets(sockets); });

    span.AddTag(tracing::kAttempts, holder->retry_.current);
    if (holder->deadline_propagation_config_.update_header) {
        span.AddTag("propagated_timeout_ms", holder->remote_timeout_.count());
    }

    if (err) {
        if (easy.rate_limit_error()) {
            // The most probable cause, takes precedence
            err = easy.rate_limit_error();
        }

        holder->middlewares_pipeline_.HookOnError(holder->GetEditableRequestInstance(), err);

        span.AddTag(tracing::kErrorFlag, true);
        span.AddTag(tracing::kErrorMessage, err.message());
        span.AddTag(tracing::kHttpResponseStatusCode, kFakeHttpErrorCode);

        if (holder->errorbuffer_.front()) {
            LOG_DEBUG() << "cURL error details: " << holder->errorbuffer_.data();
        }

        holder->FinishSpan();

        const utils::Overloaded visitor{
            [&holder, &err](FullBufferedData& buffered_data) {
                {
                    [[maybe_unused]] const auto cleanup = holder->response_move();
                }
                auto promise = std::move(buffered_data.promise);
                // The task will wake up and may reuse RequestState.
                promise.set_exception(holder->PrepareException(err));
            },
            [](StreamData& stream_data) {
                auto producer = std::move(stream_data.queue_producer);
                // The task will wake up and may reuse RequestState.
                std::move(producer).Reset();
            },
            [&holder, &err](WebSocketHandshakeData& data) {
                {
                    [[maybe_unused]] const auto cleanup = holder->response_move();
                }
                auto promise = std::move(data.promise);
                // The task will wake up and may reuse RequestState.
                promise.set_exception(holder->PrepareException(err));
            },
        };
        std::visit(visitor, holder->data_);
    } else {
        span.AddTag(tracing::kHttpResponseStatusCode, status_code);
        if (!stream_data) {
            // In the stream API the status code is already set, and the user may already be reading it.
            holder->response()->SetStatusCode(status_code);
        }
        holder->response()->SetStats(easy.get_local_stats());

        if (holder->response()->IsError()) {
            span.AddTag(tracing::kErrorFlag, true);
        }

        holder->middlewares_pipeline_.HookOnCompleted(holder->GetEditableRequestInstance(), *holder->response());

        holder->FinishSpan();

        const utils::Overloaded visitor{
            [&holder](FullBufferedData& buffered_data) {
                auto promise = std::move(buffered_data.promise);
                // The task will wake up and may reuse RequestState.
                promise.set_value(holder->response_move());
            },
            [](StreamData& stream_data) {
                auto producer = std::move(stream_data.queue_producer);
                // The task will wake up and may reuse RequestState.
                std::move(producer).Reset();
            },
            [&holder, &easy](WebSocketHandshakeData& data) {
                auto promise = std::move(data.promise);
                // Preamble was drained on the curl thread before multi remove.
                promise.set_value(WebSocketResponse(
                    holder->response_move(),
                    std::move(easy.extracted_socket()),
                    easy.TakeCapturedSocketPreamble()
                ));
            }
        };
        std::visit(visitor, holder->data_);
    }
    holder->RequestCompleted();
    // it is unsafe to touch any content of holder after this point!
}

void RequestState::OnRetry(std::shared_ptr<RequestState> holder, std::error_code err) {
    UASSERT(holder);
    UASSERT(holder->span_storage_);
    LOG_TRACE() << "RequestImpl::on_retry" << tracing::impl::LogSpanAsLastNoCurrent{holder->span_storage_->Get()};

    // We do not need to retry:
    // - if we got result and HTTP code is good
    // - if we used all attempts
    // - if failed to reach server, and we should not retry on fails
    // - if this request was cancelled
    bool not_need_retry =
        (!err && !holder->ShouldRetryResponse()) || (holder->retry_.current >= holder->retry_.retries) ||
        (err && !holder->retry_.on_fails) || holder->is_cancelled_.load();

    if (!not_need_retry) {
        not_need_retry = !holder->middlewares_pipeline_.HookOnRetry(holder->GetEditableRequestInstance());
    }

    if (not_need_retry) {
        // finish if no need to retry
        RequestState::OnCompleted(std::move(holder), err);
    } else {
        // calculate backoff before retry
        const auto eb_power = std::clamp(holder->retry_.current - 1, 0, kEBMaxPower);
        const auto backoff = kEBBaseTime * (utils::RandRange(1 << eb_power) + 1);

        holder->UpdateTimeoutFromDeadline(backoff);
        if (holder->remote_timeout_ <= std::chrono::milliseconds::zero()) {
            holder->deadline_expired_ = true;
            RequestState::OnCompleted(std::move(holder), err);
            return;
        }

        holder->AccountResponse(err);

        // increase try
        ++holder->retry_.current;
        holder->easy().mark_retry();

        holder->retry_.timer.emplace(holder->easy().GetThreadControl());

        // call on_retry_timer on timer
        auto& holder_ref = *holder;
        holder_ref.retry_.timer->SingleshotAsync(backoff, [holder = std::move(holder)](std::error_code err) {
            holder->OnRetryTimer(err);
        });
    }
}

void RequestState::OnRetryTimer(std::error_code err) {
    // if there is no error with timer call perform, otherwise finish
    if (!err) {
        PerformRequest([holder = shared_from_this()](std::error_code err) mutable {
            RequestState::OnRetry(std::move(holder), err);
        });
    } else {
        OnCompleted(shared_from_this(), err);
    }
}

void RequestState::ParseSingleCookie(std::string_view cookie) {
    if (auto parsed_cookie = server::http::Cookie::FromString(cookie)) {
        [[maybe_unused]] auto
            [it, ok] = response_->cookies().try_emplace(parsed_cookie->Name(), std::move(*parsed_cookie));
        if (!ok) {
            it->second = std::move(*parsed_cookie);
            LOG_DEBUG() << "Overwriting cookie '" + it->first + "', duplicate found";
        }
    }
}

void RequestState::ParseHeader(std::string_view header) try
{
    /* It is a fast path in curl's thread (io thread).  Creation of tmp
     * std::string, boost::trim_right_if(), etc. is too expensive. */

    const auto last_non_space_pos = RfindNotSpace(header);
    if (last_non_space_pos == std::string_view::npos) {
        const auto status_code = static_cast<Status>(easy().get_response_code());
        response()->SetStatusCode(status_code);
        return;
    }
    header = header.substr(0, last_non_space_pos + 1);

    if (IsHttpStatusLineStart(header)) {
        if (!response()->headers().empty()) {
            LOG_INFO() << "Drop headers: " << (response_->headers() | std::views::keys);
            // In case of redirect drop 1st response headers
            response_->headers().clear();
        }
        return;
    }

    const auto col_pos = header.find(':');
    if (col_pos == std::string_view::npos) {
        LOG_WARNING() << "Incorrect header line: " << header;
        return;
    }

    const auto key = header.substr(0, col_pos);
    auto value = header.substr(col_pos + 1);

    if (IsSetCookie(key)) {
        ParseSingleCookie(value);
        return;
    }

    // From https://tools.ietf.org/html/rfc7230#page-22 :
    //
    // header-field   = field-name ":" OWS field-value OWS
    // OWS            = *( SP / HTAB )
    value = SkipSpaceTab(value);
    if (follow_redirects_ && !easy().IsUrlUserinfoAllowed() &&
        utils::StrIcaseEqual{}(key, USERVER_NAMESPACE::http::headers::kLocation))
    {
        const auto status = static_cast<Status>(easy().get_response_code());
        if (status >= Status::kMultipleChoices && status < Status::kBadRequest && curl::HasUrlUserinfo(value)) {
            redirect_url_userinfo_rejected_ = true;
            return;
        }
    }
    response_->headers().emplace(key, value);
} catch (const std::exception& e) {
    LOG_ERROR() << "Failed to parse header: " << e.what();
}

void RequestState::SetMiddlewaresList(const std::vector<utils::NotNull<MiddlewareBase*>>& middlewares) {
    middlewares_pipeline_ = impl::MiddlewaresPipeline(middlewares);
}

void RequestState::SetIncompleteTlsConnectionCloseExpected(bool expect) {
    is_incomplete_tls_connection_close_expected_.store(expect, std::memory_order_release);
}

void RequestState::SetLoggedUrl(std::string url) { log_url_ = std::move(url); }

void RequestState::SetUrlTemplate(std::string url_template) { url_template_ = std::move(url_template); }

void RequestState::SetExpectedStatusCodes(ExpectedStatusCodes status_codes) {
    expected_status_codes_ = std::move(status_codes);
}

void RequestState::SetMethod(HttpMethod method) {
    switch (method) {
        case HttpMethod::kDelete:
        case HttpMethod::kOptions:
            easy().set_custom_request(ToString(method));
            break;
        case HttpMethod::kGet:
            easy().set_http_get(true);
            easy().set_custom_request(nullptr);
            break;
        case HttpMethod::kHead:
            easy().set_no_body(true);
            easy().set_custom_request(nullptr);
            break;
        // NOTE: set_post makes libcURL to read from stdin if no data is set
        case HttpMethod::kPost:
        case HttpMethod::kPut:
        case HttpMethod::kPatch:
            easy().set_custom_request(ToString(method));
            // ensure a body as we should send Content-Length for this method
            if (!easy().has_post_data()) {
                data({});
            }
            break;
    };
    method_ = method;
}

void RequestState::data(std::string data) {
    if (!data.empty()) {
        easy().add_header(kHeaderExpect, "", curl::easy::EmptyHeaderAction::kDoNotSend);
    }
    easy().set_post_fields(std::move(data));
}

void RequestState::ThrowInvalidHeader(const RequestState* state, const LocalStats& stats) {
    throw BadArgumentException(
        curl::errc::EasyErrorCode::kBadFunctionArgument,
        "CR, LF or NUL in a request header",
        state && state->log_url_ ? std::string_view{*state->log_url_} : "<redacted>",
        stats,
        ErrorKind::kClient
    );
}

const std::string& RequestState::GetLoggedOriginalUrl() const noexcept {
    // We may want to use original_url if effective_url is not available yet.
    return log_url_ ? *log_url_ : easy().get_original_url();
}

std::string_view RequestState::GetLoggedEffectiveUrl() noexcept {
    // If log_url_ exists, we use log_url_ with a semantic like original_url,
    // instead of effective_url
    return log_url_ ? *log_url_ : easy().get_effective_url();
}

engine::Future<std::shared_ptr<Response>> RequestState::async_perform(utils::impl::SourceLocation location) {
    WaitForRequestCompletion();
    auto& data = data_.emplace<FullBufferedData>();

    StartNewSpan(location);
    ResetDataForNewRequest();

    auto& span = span_storage_->Get();
    span.AddTag("stream_api", 0);

    // set place for response body
    easy().set_sink(&response_->sink_string());

    auto future = data.promise.get_future();

    if (UpdateTimeoutFromDeadlineAndCheck()) {
        PerformRequest([holder = shared_from_this()](std::error_code err) mutable {
            RequestState::OnRetry(std::move(holder), err);
        });
    }

    return future;
}

engine::Future<void> RequestState::async_perform_stream(
    const std::shared_ptr<Queue>& queue,
    utils::impl::SourceLocation location
) {
    WaitForRequestCompletion();
    auto& data = data_.emplace<StreamData>(queue->GetProducer());

    StartNewSpan(location);
    ResetDataForNewRequest();

    auto& span = span_storage_->Get();
    span.AddTag("stream_api", 1);

    easy().set_write_function(&RequestState::StreamWriteFunction);
    easy().set_write_data(this);
    // Force no retries
    retry_.retries = 1;

    auto future = data.headers_promise.get_future();

    if (UpdateTimeoutFromDeadlineAndCheck()) {
        PerformRequest([holder = shared_from_this()](std::error_code err) mutable {
            RequestState::OnCompleted(std::move(holder), err);
        });
    }

    return future;
}

engine::Future<WebSocketResponse> RequestState::async_perform_websocket_handshake(utils::impl::SourceLocation location
) {
    WaitForRequestCompletion();
    auto& data = data_.emplace<WebSocketHandshakeData>();

    StartNewSpan(location);
    ResetDataForNewRequest();

    auto& span = span_storage_->Get();
    span.AddTag("stream_api", 0);

    // set place for response body
    easy().set_sink(&response_->sink_string());
    easy().set_connect_only(2L /** websocket handshake */);
    easy().enable_socket_extraction(&impl::DrainCurlWebSocketPreamble);

    auto future = data.promise.get_future();

    if (UpdateTimeoutFromDeadlineAndCheck()) {
        PerformRequest([holder = shared_from_this()](std::error_code err) mutable {
            RequestState::OnRetry(std::move(holder), err);
        });
    }

    return future;
}

void RequestState::PerformRequest(curl::easy::handler_type handler) {
    UASSERT_MSG(!cert_ || pkey_, "Setting certificate is useless without setting private key");

    UASSERT(response_);
    response_->sink_string().clear();
    response_->body().clear();
    redirect_url_userinfo_rejected_ = false;

    handler = [holder = shared_from_this(), handler = std::move(handler)](std::error_code err) mutable {
        if (holder->redirect_url_userinfo_rejected_) {
            err = curl::errc::EasyErrorCode::kLoginDenied;
        }
        handler(err);
    };

    UpdateTimeoutHeader();

    middlewares_pipeline_.HookPerformRequest(GetEditableRequestInstance());

    if (resolver_ && retry_.current == 1) {
        engine::DetachUnscopedUnsafe(
            engine::AsyncNoTracing([this, holder = shared_from_this(), handler = std::move(handler)]() mutable {
                const auto complete_with_exception = [this] {
                    FinishSpan();
                    std::visit(
                        utils::Overloaded{
                            [](FullBufferedData& data) { data.promise.set_exception(std::current_exception()); },
                            [](WebSocketHandshakeData& data) { data.promise.set_exception(std::current_exception()); },
                            [](StreamData&) {},
                        },
                        data_
                    );
                    RequestCompleted();
                };

                try {
                    ResolveTargetAddress(*resolver_);
                    easy().async_perform(std::move(handler));
                    return;
                } catch (const clients::dns::ResolverException& ex) {
                    // TODO: should retry - TAXICOMMON-4932
                    complete_with_exception();
                } catch (const BaseException& ex) {
                    complete_with_exception();
                }
            })
        );
    } else {
        easy().async_perform(std::move(handler));
    }
}

void RequestState::SetEasyTimeout(std::chrono::milliseconds timeout) {
    UASSERT_MSG(
        timeout >= std::chrono::seconds{0},
        fmt::format("timeout_ms < 0 ({})), uninitialized variable?", timeout)
    );
    easy().set_timeout_ms(timeout.count());
    easy().set_connect_timeout_ms(timeout.count());
}

engine::Deadline RequestState::GetDeadline() const noexcept { return deadline_; }

bool RequestState::IsDeadlineExpired() const noexcept { return deadline_expired_; }

void RequestState::UpdateTimeoutFromDeadline(std::chrono::milliseconds backoff) {
    UASSERT(remote_timeout_ >= std::chrono::milliseconds::zero());
    if (!deadline_.IsReachable()) {
        return;
    }

    const auto timeout_from_deadline = std::clamp(
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline_.TimeLeft() - backoff),
        std::chrono::milliseconds{0},
        original_timeout_
    );

    if (timeout_from_deadline != original_timeout_) {
        remote_timeout_ = timeout_from_deadline;
        timeout_updated_by_deadline_ = true;
        WithRequestStats([](RequestStats& stats) { stats.AccountTimeoutUpdatedByDeadline(); });
    }
}

bool RequestState::UpdateTimeoutFromDeadlineAndCheck(std::chrono::milliseconds backoff) {
    UpdateTimeoutFromDeadline(backoff);
    if (remote_timeout_ <= std::chrono::milliseconds::zero()) {
        deadline_expired_ = true;
        HandleDeadlineAlreadyPassed();
        return false;
    }
    return true;
}

void RequestState::UpdateTimeoutHeader() {
    if (!deadline_propagation_config_.update_header) {
        return;
    }

    easy().add_header(
        USERVER_NAMESPACE::http::headers::kXYaTaxiClientTimeoutMs,
        fmt::to_string(remote_timeout_.count()),
        curl::easy::DuplicateHeaderAction::kReplace
    );

    if (inherited_original_deadline_.has_value()) {
        const auto deadline_header = std::to_string(inherited_original_deadline_->time_since_epoch().count());
        easy().add_header(
            USERVER_NAMESPACE::http::headers::kXRequestDeadline,
            deadline_header,
            curl::easy::DuplicateHeaderAction::kReplace
        );
    } else if (deadline_.IsReachable()) {
        const auto absolute_deadline =
            std::chrono::time_point_cast<std::chrono::microseconds>(std::chrono::system_clock::now()) +
            std::chrono::duration_cast<std::chrono::microseconds>(deadline_.TimeLeft());
        const auto deadline_header = std::to_string(absolute_deadline.time_since_epoch().count());
        easy().add_header(
            USERVER_NAMESPACE::http::headers::kXRequestDeadline,
            deadline_header,
            curl::easy::DuplicateHeaderAction::kReplace
        );
    }
}

void RequestState::HandleDeadlineAlreadyPassed() {
    auto& span = span_storage_->Get();
    span.AddTag(tracing::kAttempts, retry_.current - 1);
    span.AddTag(tracing::kErrorFlag, true);
    span.AddTag("propagated_timeout_ms", 0);
    span.AddTag("cancelled_by_deadline", 1);

    WithRequestStats([](RequestStats& stats) { stats.AccountCancelledByDeadline(); });

    FinishSpan();

    auto exc = PrepareDeadlinePassedException(GetLoggedOriginalUrl(), easy().get_local_stats());

    const utils::Overloaded visitor{
        [&exc](FullBufferedData& buffered_data) {
            auto promise = std::move(buffered_data.promise);
            // The task will wake up and may reuse RequestState.
            promise.set_exception(std::move(exc));
        },
        [&exc](StreamData& stream_data) {
            if (!stream_data.headers_promise_set.exchange(true)) {
                auto promise = std::move(stream_data.headers_promise);
                // The task will wake up and may reuse RequestState.
                promise.set_exception(std::move(exc));
            }
        },
        [&exc](WebSocketHandshakeData& data) {
            auto promise = std::move(data.promise);
            promise.set_exception(std::move(exc));
        }
    };
    std::visit(visitor, data_);
    RequestCompleted();
}

void RequestState::CheckResponseDeadline(std::error_code& err, Status status_code) {
    const std::chrono::microseconds attempt_time{easy().get_total_time_usec()};

    if (!deadline_expired_ && timeout_updated_by_deadline_ &&
        (attempt_time >= remote_timeout_ || (!err && IsDeadlineExpiredResponse(status_code))))
    {
        // The most probable cause is IsDeadlineExpiredResponse, case (1).
        // Even if not, the ResponseFuture already has thrown or is preparing
        // to throw a CancelledException, so reflect it here for consistency.
        deadline_expired_ = true;
    }

    if (deadline_expired_) {
        err = std::error_code{curl::errc::EasyErrorCode::kOperationTimedout};
        span_storage_->Get().AddTag("cancelled_by_deadline", 1);
        WithRequestStats([](RequestStats& stats) { stats.AccountCancelledByDeadline(); });
    } else if (!err && IsDeadlineExpiredResponse(status_code)) {
        // IsDeadlineExpiredResponse, case (2) happened.
        err = std::error_code{curl::errc::EasyErrorCode::kOperationTimedout};
    }
}

bool RequestState::IsDeadlineExpiredResponse(Status status_code) {
    // There are two cases where deadline expires in the downstream service:
    //
    // 1. We used all of our own deadline for the attempt. Our deadline and
    // the downstream service deadline have expired at about the same time.
    // This case SHOULD NOT be retried.
    //
    // 2. We set a "small" timeout for the attempt that is less than our
    // own deadline. The downstream service deadline (taken from the
    // timeout) has expired, but deadline of the current task has not yet
    // expired. This case SHOULD be retried.
    return (
        deadline_propagation_config_.update_header && status_code >= kLeastHttpCodeForDeadlineExpired &&
        response_->headers().contains(USERVER_NAMESPACE::http::headers::kXYaTaxiDeadlineExpired)
    );
}

bool RequestState::ShouldRetryResponse() {
    const auto status_code = static_cast<Status>(easy().get_response_code());

    if (IsDeadlineExpiredResponse(status_code)) {
        // See IsDeadlineExpiredResponse, case (2).
        return !timeout_updated_by_deadline_ && retry_.on_fails;
    }

    return status_code >= kLeastBadHttpCodeForEB;
}

void RequestState::AccountResponse(std::error_code err) {
    const auto attempts = retry_.current;

    const auto time_to_start = std::chrono::duration_cast<std::chrono::microseconds>(easy().time_to_start());

    WithRequestStats([this, err, attempts, time_to_start](RequestStats& stats) {
        stats.StoreTimeToStart(time_to_start);
        if (err) {
            stats.FinishEc(err, attempts);
        } else {
            stats.FinishOk(static_cast<int>(easy().get_response_code()), attempts);
        }
    });
}

std::exception_ptr RequestState::PrepareException(std::error_code err) {
    if (deadline_expired_) {
        return PrepareDeadlinePassedException(GetLoggedEffectiveUrl(), easy().get_local_stats());
    }

    return http::PrepareException(err, GetLoggedEffectiveUrl(), easy().get_local_stats());
}

void RequestState::ThrowDeadlineExpiredException() {
    // This method may be called in parallel with request handling, fetching
    // effective_url_ or local stats is unsafe.
    std::rethrow_exception(PrepareDeadlinePassedException(GetLoggedOriginalUrl(), LocalStats{}));
}

LocalStats RequestState::FetchLocalStats() {
    // The ev thread may be handling the request, and cURL handles are not thread-safe.
    return easy().GetThreadControl().RunInEvLoopSyncWithResult([this] { return easy().get_local_stats(); });
}

void RequestState::ResetDataForNewRequest() {
    response_ = std::make_shared<Response>();
    response_->SetExpectedStatusCodes(expected_status_codes_);
    response_->SetStatusCode(Status::kInvalid);

    is_cancelled_ = false;
    retry_.current = 1;
    remote_timeout_ = original_timeout_;
    deadline_ = server::request::GetTaskInheritedDeadline();
    inherited_original_deadline_ = server::request::GetTaskInheritedOriginalDeadline();
    deadline_expired_ = false;
    timeout_updated_by_deadline_ = false;

    ApplyTestsuiteConfig();

    // Testsuite config might have changed the timeout, so add the tag here.
    // Note: HookPerformRequest can potentially change timeout manually
    // per-attempt. These changes are currently ignored.
    span_storage_->Get().AddTag(tracing::kTimeoutMs, original_timeout_.count());

    // Ignore deadline propagation when setting cURL timeout to avoid closing
    // connections on deadline expiration. The connection will still be closed if
    // the original timeout is exceeded.
    SetEasyTimeout(original_timeout_);

    StartStats();

    ResetRequestCompletion();
}

size_t RequestState::StreamWriteFunction(char* ptr, size_t size, size_t nmemb, void* userdata) {
    const size_t actual_size = size * nmemb;
    const std::string_view chunk{ptr, actual_size};
    RequestState& rs = *static_cast<RequestState*>(userdata);
    auto* stream_data = std::get_if<StreamData>(&rs.data_);
    UASSERT(stream_data);

    LOG_DEBUG()
        << fmt::format("Got bytes in stream API chunk, chunk of ({} bytes)", actual_size)
        << tracing::impl::LogSpanAsLastNoCurrent{rs.span_storage_->Get()};

    std::string buffer(chunk);
    auto& queue_producer = stream_data->queue_producer;

    if (!stream_data->headers_promise_set.exchange(true)) {
        stream_data->headers_promise.set_value();
        LOG_DEBUG() << "Stream API, status code is set (with body)";
    }

    if (queue_producer.PushNoblock(std::move(buffer))) {
        return actual_size;
    }
    LOG_DEBUG() << "PushNoblock() has failed";

    if (queue_producer.Queue()->NoMoreConsumers()) {
        return actual_size;
    }

    LOG_DEBUG() << "There are some alive consumers";

    UINVARIANT(false, "not implemented CURL_WRITEFUNC_PAUSE TAXICOMMON-5611");

    return CURL_WRITEFUNC_PAUSE;
}

void RequestState::ApplyTestsuiteConfig() {
    if (!testsuite_config_) {
        return;
    }

    const auto& prefixes = testsuite_config_->allowed_url_prefixes;
    if (!prefixes.empty()) {
        auto url = easy().get_original_url();
        if (!IsPrefix(url, prefixes) && !IsPrefix(url, allowed_urls_extra_)) {
            utils::AbortWithStacktrace(fmt::format(
                "{} forbidden by testsuite config, allowed prefixes={}, "
                "extra prefixes={}",
                url,
                fmt::join(prefixes, ", "),
                fmt::join(allowed_urls_extra_, ", ")
            ));
        }
    }

    const auto& timeout = testsuite_config_->http_request_timeout;
    if (timeout) {
        set_timeout(std::chrono::milliseconds(*timeout).count());
    }

    easy().add_header(kTestsuiteSupportedErrorsKey, GetTestsuiteSupportedErrors());
}

void RequestState::StartNewSpan(utils::impl::SourceLocation location) {
    UINVARIANT(!span_storage_, "Attempt to reuse request while the previous one has not finished");

    std::string span_name;
    if (url_template_.has_value()) {
        span_name = utils::StrCat(ToStringView(method_), " ", url_template_.value());
    } else {
        span_name = utils::StrCat(
            ToStringView(method_),
            " ",
            USERVER_NAMESPACE::http::ExtractHostname(easy().get_original_url())
        );
    }
    const auto read_baggage_header = []() -> std::optional<std::string> {
        const auto* baggage = baggage::BaggageManager::TryGetBaggage();
        return baggage ? std::optional{baggage->ToString()} : std::nullopt;
    };
    auto baggage_header = read_baggage_header();
    const bool initially_invalid_baggage = baggage_header && !curl::IsValidHeaderPart(*baggage_header);

    span_storage_.emplace(std::move(span_name), location);
    auto& span = span_storage_->Get();

    if (!initially_invalid_baggage) {
        auto request_editable_instance = GetEditableRequestInstance();
        tracing_manager_->FillRequestWithTracingContext(span, request_editable_instance);
        middlewares_pipeline_.HookCreateSpan(request_editable_instance, span);
        baggage_header = read_baggage_header();
    }
    span.AddTag(
        tracing::kServerAddress,
        std::string{USERVER_NAMESPACE::http::ExtractHostname(easy().get_original_url())}
    );
    span.AddTag(tracing::kHttpRequestMethod, std::string{ToStringView(method_)});
    if (url_template_.has_value()) {
        span.AddTag(tracing::kHttpUrlTemplate, url_template_.value());
    }
    span.AddTag(tracing::kMaxAttempts, retry_.retries);

    if (initially_invalid_baggage || (baggage_header && !curl::IsValidHeaderPart(*baggage_header))) {
        if (auto* stream = std::get_if<StreamData>(&data_)) {
            std::move(stream->queue_producer).Reset();
        }
        span.AddTag(tracing::kUrlFull, log_url_.value_or("<redacted>"));
        span.AddTag(tracing::kErrorFlag, true);
        if (initially_invalid_baggage) {
            span_storage_.reset();
        } else {
            FinishSpan();
        }
        ThrowInvalidHeader(this);
    }

    // Span is local to a Request, it is not related to current coroutine
    span.DetachFromCoroStack();

    if (baggage_header) {
        LOG_DEBUG() << fmt::format("Send baggage: {}", *baggage_header);
        easy().add_header(
            USERVER_NAMESPACE::http::headers::kXBaggage,
            *baggage_header,
            curl::easy::EmptyHeaderAction::kDoNotSend,
            curl::easy::DuplicateHeaderAction::kReplace
        );
    }
    span.AddTag(tracing::kUrlFull, GetLoggedOriginalUrl());
}

void RequestState::FinishSpan() {
    middlewares_pipeline_.HookOnRequestFinished(GetEditableRequestInstance(), span_storage_->Get());
    span_storage_.reset();
}

void RequestState::StartStats() {
    if (!dest_req_stats_) {
        dest_req_stats_ = dest_stats_.GetStatisticsForDestinationAuto(destination_metric_name_);
        if (dest_req_stats_) {
            sharded_dest_req_stats_ = dest_stats_.GetShardedStatisticsForDestination(destination_metric_name_);
        }
    }

    WithRequestStats([](RequestStats& stats) { stats.Start(); });
}

template <typename Func>
void RequestState::WithRequestStats(const Func& func) {
    static_assert(std::is_invocable_v<const Func&, RequestStats&>);
    func(stats_);
    if (dest_req_stats_) {
        func(*dest_req_stats_);
    }
    if (sharded_dest_req_stats_) {
        func(*sharded_dest_req_stats_);
    }
}

void RequestState::ResolveTargetAddress(clients::dns::Resolver& resolver) {
    const auto deadline = engine::Deadline::FromDuration(remote_timeout_);

    const static std::string kEmptyString;
    const std::string& proxy_url = proxy_url_ ? *proxy_url_ : kEmptyString;
    const MaybeOwnedUrl target{proxy_url, easy()};

    const std::string hostname = target.Get().GetHostPtr().get();

    // CURLOPT_RESOLV hostnames cannot contain colons (as IPv6 addresses do), skip
    if (hostname.find(':') != std::string::npos) {
        return;
    }

    const auto addrs = resolver.Resolve(hostname, deadline);
    auto addr_strings = addrs | std::views::transform([](const auto& addr) { return addr.PrimaryAddressString(); });

    easy().add_resolve(hostname, target.Get().GetPortPtr().get(), fmt::to_string(fmt::join(addr_strings, ",")));
}

void RequestState::SetTracingManager(const tracing::TracingManagerBase& m) { tracing_manager_ = m; }

MiddlewareRequest RequestState::GetEditableRequestInstance() { return MiddlewareRequest(*this); }

void RequestState::SetWaitToken(utils::impl::WaitTokenStorageLock&& wait_token) { wait_token_ = std::move(wait_token); }

void RequestState::ResetRequestCompletion() { request_completed_.Reset(); }

void RequestState::RequestCompleted() { request_completed_.Send(); }

void RequestState::WaitForRequestCompletion() {
    if (request_completed_.WaitForEvent()) {
        return;
    }

    UASSERT(engine::current_task::ShouldCancel());
    throw CancelException(
        "Wait for the previous HTTP response was aborted due to task cancellation",
        FetchLocalStats(),
        ErrorKind::kCancel
    );
}

}  // namespace clients::http

USERVER_NAMESPACE_END
