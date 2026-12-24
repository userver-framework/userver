#pragma once

#include <array>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <userver/clients/dns/resolver_fwd.hpp>
#include <userver/clients/http/config.hpp>
#include <userver/clients/http/error.hpp>
#include <userver/clients/http/expected_status_codes.hpp>
#include <userver/clients/http/form.hpp>
#include <userver/clients/http/impl/middlewares_pipeline.hpp>
#include <userver/clients/http/local_stats.hpp>
#include <userver/clients/http/request.hpp>
#include <userver/clients/http/response_future.hpp>
#include <userver/concurrent/queue.hpp>
#include <userver/crypto/certificate.hpp>
#include <userver/crypto/private_key.hpp>
#include <userver/engine/deadline.hpp>
#include <userver/engine/future.hpp>
#include <userver/engine/single_consumer_event.hpp>
#include <userver/http/common_headers.hpp>
#include <userver/http/url.hpp>
#include <userver/server/request/task_inherited_data.hpp>
#include <userver/tracing/in_place_span.hpp>
#include <userver/tracing/manager.hpp>
#include <userver/tracing/span.hpp>
#include <userver/tracing/tags.hpp>
#include <userver/utils/impl/wait_token_storage.hpp>
#include <userver/utils/not_null.hpp>
#include <userver/utils/zstring_view.hpp>

#include <clients/http/destination_statistics.hpp>
#include <clients/http/easy_wrapper.hpp>
#include <clients/http/testsuite.hpp>
#include <crypto/helpers.hpp>
#include <engine/ev/watcher/timer_watcher.hpp>

USERVER_NAMESPACE_BEGIN

namespace clients::http {

constexpr std::string_view kHeaderExpect = "Expect";

class StreamedResponse;
class WebSocketResponse;
class ConnectTo;

class RequestState : public std::enable_shared_from_this<RequestState> {
public:
    RequestState(
        impl::EasyWrapper&&,
        RequestStats&& req_stats,
        DestinationStatistics& dest_stats,
        clients::dns::Resolver* resolver,
        const tracing::TracingManagerBase& tracing_manager
    );
    ~RequestState();

    [[noreturn]] static void ThrowInvalidHeader(const RequestState* state, const LocalStats& stats = {});

    using Queue = concurrent::StringStreamQueue;

    /// Perform async http request
    engine::Future<std::shared_ptr<Response>> async_perform(
        utils::impl::SourceLocation location = utils::impl::SourceLocation::Current()
    );

    /// Perform streaming http request, returns headers future
    engine::Future<void> async_perform_stream(
        const std::shared_ptr<Queue>& queue,
        utils::impl::SourceLocation location = utils::impl::SourceLocation::Current()
    );

    engine::Future<WebSocketResponse> async_perform_websocket_handshake(
        utils::impl::SourceLocation location = utils::impl::SourceLocation::Current()
    );

    /// set redirect flags
    void follow_redirects(bool follow);
    /// set verify flags
    void verify(bool verify);
    /// set file holding one or more certificates to verify the peer with
    void ca_info(utils::zstring_view file_path);
    /// set certificate to verify the peer with
    void ca(crypto::Certificate cert);
    /// set CRL-file
    void crl_file(utils::zstring_view file_path);
    /// set private key and certificate from memory
    void client_key_cert(crypto::PrivateKey pkey, crypto::Certificate cert);
    /// Set HTTP version
    void http_version(curl::easy::http_version_t version);
    /// set timeout value
    void set_timeout(long timeout_ms);
    /// set number of retries
    void retry(short retries, bool on_fails);
    /// set unix socket as transport instead of TCP
    void unix_socket_path(utils::zstring_view path);
    /// set connect_to option
    void connect_to(const ConnectTo& connect_to);
    /// sets proxy to use
    void proxy(utils::zstring_view value);
    /// sets proxy auth type to use
    void proxy_auth_type(curl::easy::proxyauth_t value);
    /// sets proxy auth type and credentials to use
    void http_auth_type(
        curl::easy::httpauth_t value,
        bool auth_only,
        utils::zstring_view user,
        utils::zstring_view password
    );

    /// get timeout value in milliseconds
    long timeout() const { return original_timeout_.count(); }
    /// get retries count
    short retries() const { return retry_.retries; }

    engine::Deadline GetDeadline() const noexcept;
    /// true iff *we detected* that the deadline has expired
    bool IsDeadlineExpired() const noexcept;

    [[noreturn]] void ThrowDeadlineExpiredException();

    /// Returns the stats of the request, which may still be running. Waits for the ev thread.
    LocalStats FetchLocalStats();

    /// cancel request
    void Cancel();

    void SetDestinationMetricNameAuto(std::string destination);

    void SetDestinationMetricName(const std::string& destination);

    void SetTestsuiteConfig(const std::shared_ptr<const TestsuiteConfig>& config);

    void SetAllowedUrlsExtra(const std::vector<std::string>& urls);

    void DisableReplyDecoding();

    void SetCancellationPolicy(CancellationPolicy cp);

    CancellationPolicy GetCancellationPolicy() const;

    void SetDeadlinePropagationConfig(const DeadlinePropagationConfig& deadline_propagation_config);

    curl::easy& easy() { return easy_.Easy(); }
    const curl::easy& easy() const { return easy_.Easy(); }
    std::shared_ptr<Response> response() const { return response_; }
    std::shared_ptr<Response> response_move() { return std::move(response_); }

    void SetMiddlewaresList(const std::vector<utils::NotNull<MiddlewareBase*>>& middlewares);
    void SetIncompleteTlsConnectionCloseExpected(bool expect);
    void SetLoggedUrl(std::string url);
    void SetUrlTemplate(std::string url_template);
    std::optional<std::string_view> GetUrlTemplate() const noexcept { return url_template_; }

    void SetExpectedStatusCodes(ExpectedStatusCodes status_codes);
    void SetMethod(clients::http::HttpMethod method);
    HttpMethod GetMethod() const noexcept { return method_; }
    void data(std::string data);
    void SetEasyTimeout(std::chrono::milliseconds timeout);

    void SetTracingManager(const tracing::TracingManagerBase&);

    void SetWaitToken(utils::impl::WaitTokenStorageLock&&);

    /// true if proxy was set using proxy method
    bool IsProxySet() const;

    MiddlewareRequest GetEditableRequestInstance();

private:
    /// final callback that calls user callback and set value in promise
    static void OnCompleted(std::shared_ptr<RequestState>, std::error_code err);
    /// retry callback
    static void OnRetry(std::shared_ptr<RequestState>, std::error_code err);
    /// header function curl callback
    static size_t OnHeader(void* ptr, size_t size, size_t nmemb, void* userdata);

    /// certificate function curl callback
    static curl::native::CURLcode OnCertificateRequest(void* curl, void* sslctx, void* userdata) noexcept;

    /// parse one header
    void ParseHeader(std::string_view header);
    void ParseSingleCookie(std::string_view cookie);
    /// simply run perform_request if there is now errors from timer
    void OnRetryTimer(std::error_code err);
    /// run curl async_request, called once per attempt
    void PerformRequest(curl::easy::handler_type handler);

    void UpdateTimeoutFromDeadline(std::chrono::milliseconds backoff);
    [[nodiscard]] bool UpdateTimeoutFromDeadlineAndCheck(std::chrono::milliseconds backoff = {});
    void UpdateTimeoutHeader();
    void HandleDeadlineAlreadyPassed();
    void CheckResponseDeadline(std::error_code& err, Status status_code);
    bool IsDeadlineExpiredResponse(Status status_code);
    bool ShouldRetryResponse();

    const std::string& GetLoggedOriginalUrl() const noexcept;
    std::string_view GetLoggedEffectiveUrl() noexcept;

    static size_t StreamWriteFunction(char* ptr, size_t size, size_t nmemb, void* userdata);

    void AccountResponse(std::error_code err);
    std::exception_ptr PrepareException(std::error_code err);

    void ResetDataForNewRequest();
    void ApplyTestsuiteConfig();
    void StartNewSpan(utils::impl::SourceLocation location);
    void FinishSpan();
    void StartStats();

    template <typename Func>
    void WithRequestStats(const Func& func);

    void ResolveTargetAddress(clients::dns::Resolver& resolver);

    void ResetRequestCompletion();
    void RequestCompleted();
    void WaitForRequestCompletion();

    // should be the first member to prevent HttpClient destruction before destruction of RequestState fields
    utils::impl::WaitTokenStorageLock wait_token_;
    /// curl handler wrapper
    impl::EasyWrapper easy_;
    RequestStats stats_;
    std::optional<RequestStats> dest_req_stats_;
    std::optional<RequestStats> sharded_dest_req_stats_;
    CancellationPolicy cancellation_policy_{CancellationPolicy::kCancel};

    DestinationStatistics& dest_stats_;
    std::string destination_metric_name_;

    std::shared_ptr<const TestsuiteConfig> testsuite_config_;
    std::vector<std::string> allowed_urls_extra_;

    crypto::PrivateKey pkey_;
    crypto::Certificate cert_;
    crypto::Certificate ca_;

    /// response
    std::shared_ptr<Response> response_;

    /// the timeout value provided by user (or the default)
    std::chrono::milliseconds original_timeout_;
    /// the timeout propagated to the downstream service
    std::chrono::milliseconds remote_timeout_;

    DeadlinePropagationConfig deadline_propagation_config_;
    /// original absolute deadline from task inherited data
    std::optional<server::request::TaskInheritedOriginalDeadline> inherited_original_deadline_;
    /// deadline from current task
    engine::Deadline deadline_;
    bool timeout_updated_by_deadline_{false};
    bool deadline_expired_{false};

    utils::NotNull<const tracing::TracingManagerBase*> tracing_manager_;
    /// struct for reties
    struct {
        /// maximum number of retries
        short retries{1};
        /// current retry
        short current{1};
        /// flag for treating network errors as reason for retry
        bool on_fails{false};
        /// pointer to timer
        std::optional<engine::ev::TimerWatcher> timer;
    } retry_;

    std::optional<tracing::InPlaceSpan> span_storage_;
    std::optional<std::string> log_url_;

    std::optional<std::string> url_template_;
    ExpectedStatusCodes expected_status_codes_;
    HttpMethod method_{HttpMethod::kGet};
    bool follow_redirects_{false};
    bool redirect_url_userinfo_rejected_{false};

    std::atomic<bool> is_cancelled_{false};
    std::atomic<bool> is_incomplete_tls_connection_close_expected_{false};
    std::array<char, CURL_ERROR_SIZE> errorbuffer_{};

    clients::dns::Resolver* resolver_{nullptr};
    std::optional<std::string> proxy_url_;
    impl::MiddlewaresPipeline middlewares_pipeline_;

    struct StreamData {
        StreamData(Queue::Producer&& queue_producer)
            : queue_producer(std::move(queue_producer))
        {}

        Queue::Producer queue_producer;
        std::atomic<bool> headers_promise_set{false};
        engine::Promise<void> headers_promise;
    };

    struct FullBufferedData {
        engine::Promise<std::shared_ptr<Response>> promise;
    };

    struct WebSocketHandshakeData {
        engine::Promise<WebSocketResponse> promise;
    };

    std::variant<FullBufferedData, StreamData, WebSocketHandshakeData> data_;

    engine::SingleConsumerEvent request_completed_{engine::SingleConsumerEvent::NoAutoReset{}};
};

}  // namespace clients::http

USERVER_NAMESPACE_END
