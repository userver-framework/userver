#include <userver/clients/http/request.hpp>

#include <chrono>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include <userver/clients/http/connect_to.hpp>
#include <userver/clients/http/error.hpp>
#include <userver/clients/http/form.hpp>
#include <userver/clients/http/impl/request_backend.hpp>
#include <userver/clients/http/response_future.hpp>
#include <userver/clients/http/streamed_response.hpp>
#include <userver/clients/http/websocket_response.hpp>
#include <userver/concurrent/queue.hpp>
#include <userver/engine/future.hpp>
#include <userver/http/common_headers.hpp>
#include <userver/http/url.hpp>
#include <userver/tracing/span.hpp>
#include <userver/tracing/tags.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/str_icase.hpp>
#include <userver/utils/trivial_map.hpp>

#include <clients/http/destination_statistics.hpp>
#include <clients/http/easy_wrapper.hpp>
#include <clients/http/request_state.hpp>
#include <clients/http/statistics.hpp>
#include <clients/http/testsuite.hpp>
#include <crypto/helpers.hpp>
#include <curl-ev/easy.hpp>
#include <engine/ev/watcher/timer_watcher.hpp>

USERVER_NAMESPACE_BEGIN

namespace clients::http {

namespace {

constexpr utils::TrivialBiMap kHttpMethodMap([](auto selector) {
    return selector()
        .Case(HttpMethod::kGet, "GET")
        .Case(HttpMethod::kHead, "HEAD")
        .Case(HttpMethod::kPost, "POST")
        .Case(HttpMethod::kPut, "PUT")
        .Case(HttpMethod::kPatch, "PATCH")
        .Case(HttpMethod::kDelete, "DELETE")
        .Case(HttpMethod::kOptions, "OPTIONS")
        .Case(HttpMethod::kTrace, "TRACE");
});

curl::easy::http_version_t ToNative(HttpVersion version) {
    switch (version) {
        case HttpVersion::kDefault:
            return curl::easy::http_version_t::http_version_none;
        case HttpVersion::k10:
            return curl::easy::http_version_t::http_version_1_0;
        case HttpVersion::k11:
            return curl::easy::http_version_t::http_version_1_1;
        case HttpVersion::k2:
            return curl::easy::http_version_t::http_version_2_0;
        case HttpVersion::k2Tls:
            return curl::easy::http_version_t::http_version_2tls;
        case HttpVersion::k2PriorKnowledge:
            return curl::easy::http_version_t::http_version_2_prior_knowledge;
    }

    UINVARIANT(false, "Unexpected HTTP version");
}

constexpr utils::TrivialBiMap kAuthTypeMap = [](auto selector) {
    return selector()
        .Case("basic", ProxyAuthType::kBasic)
        .Case("digest", ProxyAuthType::kDigest)
        .Case("digest_ie", ProxyAuthType::kDigestIE)
        .Case("bearer", ProxyAuthType::kBearer)
        .Case("negotiate", ProxyAuthType::kNegotiate)
        .Case("ntlm", ProxyAuthType::kNtlm)
        .Case("ntlm_wb", ProxyAuthType::kNtlmWb)
        .Case("any", ProxyAuthType::kAny)
        .Case("any_safe", ProxyAuthType::kAnySafe);
};

curl::easy::httpauth_t HttpAuthTypeToNative(HttpAuthType value) {
    switch (value) {
        case HttpAuthType::kBasic:
            return curl::easy::auth_basic;
        case HttpAuthType::kDigest:
            return curl::easy::auth_digest;
        case HttpAuthType::kDigestIE:
            return curl::easy::auth_digest_ie;
        case HttpAuthType::kNegotiate:
            return curl::easy::auth_negotiate;
        case HttpAuthType::kNtlm:
            return curl::easy::auth_ntlm;
        case HttpAuthType::kNtlmWb:
            return curl::easy::auth_ntlm_wb;
        case HttpAuthType::kAny:
            return curl::easy::auth_any;
        case HttpAuthType::kAnySafe:
            return curl::easy::auth_any_safe;
    }

    UINVARIANT(false, "Unexpected http auth type");
}

curl::easy::proxyauth_t ProxyAuthTypeToNative(ProxyAuthType value) {
    switch (value) {
        case ProxyAuthType::kBasic:
            return curl::easy::proxy_auth_basic;
        case ProxyAuthType::kDigest:
            return curl::easy::proxy_auth_digest;
        case ProxyAuthType::kDigestIE:
            return curl::easy::proxy_auth_digest_ie;
        case ProxyAuthType::kBearer:
            return curl::easy::proxy_auth_bearer;
        case ProxyAuthType::kNegotiate:
            return curl::easy::proxy_auth_negotiate;
        case ProxyAuthType::kNtlm:
            return curl::easy::proxy_auth_ntlm;
        case ProxyAuthType::kNtlmWb:
            return curl::easy::proxy_auth_ntlm_wb;
        case ProxyAuthType::kAny:
            return curl::easy::proxy_auth_any;
        case ProxyAuthType::kAnySafe:
            return curl::easy::proxy_auth_anysafe;
    }

    UINVARIANT(false, "Unexpected proxy auth type");
}

bool IsUserAgentHeader(std::string_view header_name) {
    return utils::StrIcaseEqual{}(header_name, USERVER_NAMESPACE::http::headers::kUserAgent);
}

void CheckHeaderPart(const RequestState* state, std::string_view value) {
    if (!curl::IsValidHeaderPart(value)) {
        RequestState::ThrowInvalidHeader(state);
    }
}

template <class Range>
void CheckHeaders(const RequestState* state, const Range& headers) {
    // Validate the entire input before changing the reusable request.
    for (const auto& [name, value] : headers) {
        CheckHeaderPart(state, name);
        CheckHeaderPart(state, value);
    }
}

void SetUserAgent(curl::easy& easy, utils::zstring_view value) { easy.set_user_agent(value); }

template <class Range>
void SetHeaders(curl::easy& easy, const Range& headers_range) {
    for (const auto& [name, value] : headers_range) {
        if (!IsUserAgentHeader(name)) {
            easy.add_header(name, value);
        } else {
            clients::http::SetUserAgent(easy, value);
        }
    }
}

template <class Range>
void SetCookies(curl::easy& easy, const Range& cookies_range) {
    std::string cookie_str;
    for (const auto& [name, value] : cookies_range) {
        if (!cookie_str.empty()) {
            cookie_str += "; ";
        }
        cookie_str += name;
        cookie_str += '=';
        cookie_str += value;
    }
    easy.set_cookie(cookie_str);
}

template <class Range>
void SetProxyHeaders(curl::easy& easy, const Range& headers_range) {
    for (const auto& [name, value] : headers_range) {
        easy.add_proxy_header(name, value);
    }
}

bool IsAllowedSchemaInUrl(std::string_view url) {
    static constexpr std::string_view kAllowedSchemas[] = {"http://", "https://", "ws://", "wss://"};

    for (const std::string_view allowed_schema : kAllowedSchemas) {
        if (utils::StrIcaseEqual{}(allowed_schema, url.substr(0, allowed_schema.size()))) {
            return true;
        }
    }
    return false;
}

}  // namespace

std::string_view ToStringView(HttpMethod method) { return utils::impl::EnumToStringView(method, kHttpMethodMap); }

HttpMethod HttpMethodFromString(std::string_view method_str) {
    if (auto method = kHttpMethodMap.TryFindBySecond(method_str)) {
        return *method;
    }

    throw std::runtime_error(
        fmt::format("Unsupported http method '{}' (must be one of {})", method_str, kHttpMethodMap.DescribeSecond())
    );
}

ProxyAuthType ProxyAuthTypeFromString(std::string_view auth_name) {
    auto value = kAuthTypeMap.TryFindICase(auth_name);
    if (!value) {
        throw std::runtime_error(
            fmt::format("Unknown proxy auth type '{}' (must be one of {})", auth_name, kAuthTypeMap.DescribeFirst())
        );
    }
    return *value;
}

// Request implementation

Request::Request(std::shared_ptr<impl::RequestBackend> backend)
    : alternative_(std::move(backend))
{
    UINVARIANT(alternative_, "HTTP request backend must not be null");
}

Request::Request(
    impl::EasyWrapper&& wrapper,
    RequestStats&& req_stats,
    DestinationStatistics& dest_stats,
    clients::dns::Resolver* resolver,
    const tracing::TracingManagerBase& tracing_manager
)
    : pimpl_(std::make_shared<
             RequestState>(std::move(wrapper), std::move(req_stats), dest_stats, resolver, tracing_manager))
{
    LOG_TRACE() << "Request::Request()";
    // default behavior follow redirects and verify ssl
    pimpl_->follow_redirects(true);
    pimpl_->verify(true);

    if (engine::current_task::ShouldCancel()) {
        throw CancelException("Failed to make HTTP request due to task cancellation", {}, ErrorKind::kCancel);
    }
}

ResponseFuture Request::async_perform(utils::impl::SourceLocation location) {
    if (alternative_) {
        return alternative_->AsyncPerform(location);
    }
    ResponseFuture future{pimpl_->async_perform(location), pimpl_};
    return future;
}

StreamedResponse Request::async_perform_stream_body(
    const std::shared_ptr<concurrent::StringStreamQueue>& queue,
    utils::impl::SourceLocation location
) {
    if (alternative_) {
        return alternative_->AsyncPerformStreamBody(queue, location);
    }
    LOG_DEBUG() << "Starting an async HTTP request with streamed response body";
    return StreamedResponse(pimpl_->async_perform_stream(queue, location), queue->GetConsumer(), pimpl_);
}

std::shared_ptr<Response> Request::perform(utils::impl::SourceLocation location) {
    if (alternative_) {
        return alternative_->Perform(location);
    }
    return async_perform(location).Get(location);
}

WebSocketResponse Request::PerformWebSocketHandshake(utils::impl::SourceLocation location) {
    if (alternative_) {
        return alternative_->PerformWebSocketHandshake(location);
    }
    return pimpl_->async_perform_websocket_handshake(location).get();
}

Request& Request::url(std::string url) & {
    if (alternative_) {
        alternative_->SetUrl(std::move(url));
        return *this;
    }
    if (!IsAllowedSchemaInUrl(url)) {
        throw BadArgumentException(curl::errc::EasyErrorCode::kUnsupportedProtocol, "Bad URL", url, {});
    }

    RequestState& impl = *pimpl_;
    std::error_code ec;
    impl.easy().set_url(std::move(url), ec);

    /// `curl::easy::set_url(std::string&&, std::error_code&)` doesn't consume the string if fails.
    if (ec) {
        // NOLINTNEXTLINE(bugprone-use-after-move)
        throw BadArgumentException(ec, "Bad URL", url, {});
    }

    impl.SetDestinationMetricNameAuto(std::string{
        USERVER_NAMESPACE::http::ExtractMetaTypeFromUrl(impl.easy().get_original_url())
    });
    return *this;
}
Request Request::url(std::string url) && { return std::move(this->url(std::move(url))); }

Request& Request::timeout(long timeout_ms) & {
    if (alternative_) {
        alternative_->SetTimeout(std::chrono::milliseconds{timeout_ms});
        return *this;
    }
    pimpl_->set_timeout(timeout_ms);
    return *this;
}
Request Request::timeout(long timeout_ms) && { return std::move(this->timeout(timeout_ms)); }

Request& Request::follow_redirects(bool follow) & {
    if (alternative_) {
        alternative_->SetFollowRedirects(follow);
        return *this;
    }
    pimpl_->follow_redirects(follow);
    return *this;
}
Request Request::follow_redirects(bool follow) && { return std::move(this->follow_redirects(follow)); }

Request& Request::verify(bool verify) & {
    if (alternative_) {
        alternative_->SetVerify(verify);
        return *this;
    }
    pimpl_->verify(verify);
    return *this;
}
Request Request::verify(bool verify) && { return std::move(this->verify(verify)); }

Request& Request::ca_info(utils::zstring_view file_path) & {
    if (alternative_) {
        alternative_->SetCaInfo(file_path);
        return *this;
    }
    pimpl_->ca_info(file_path);
    return *this;
}
Request Request::ca_info(utils::zstring_view file_path) && { return std::move(this->ca_info(file_path)); }

Request& Request::ca(crypto::Certificate cert) & {
    if (alternative_) {
        alternative_->SetCa(std::move(cert));
        return *this;
    }
    pimpl_->ca(std::move(cert));
    return *this;
}
Request Request::ca(crypto::Certificate cert) && { return std::move(this->ca(std::move(cert))); }

Request& Request::crl_file(utils::zstring_view file_path) & {
    if (alternative_) {
        alternative_->SetCrlFile(file_path);
        return *this;
    }
    pimpl_->crl_file(file_path);
    return *this;
}
Request Request::crl_file(utils::zstring_view file_path) && { return std::move(this->crl_file(file_path)); }

Request& Request::client_key_cert(crypto::PrivateKey pkey, crypto::Certificate cert) & {
    if (alternative_) {
        alternative_->SetClientKeyCert(std::move(pkey), std::move(cert));
        return *this;
    }
    pimpl_->client_key_cert(std::move(pkey), std::move(cert));
    return *this;
}
Request Request::client_key_cert(crypto::PrivateKey pkey, crypto::Certificate cert) && {
    return std::move(this->client_key_cert(std::move(pkey), std::move(cert)));
}

Request& Request::http_version(HttpVersion version) & {
    if (alternative_) {
        alternative_->SetHttpVersion(version);
        return *this;
    }
    pimpl_->http_version(ToNative(version));
    return *this;
}
Request Request::http_version(HttpVersion version) && { return std::move(this->http_version(version)); }

Request& Request::retry(short retries, bool on_fails) & {
    UASSERT_MSG(retries >= 0, "retires < 0 (" + std::to_string(retries) + "), uninitialized variable?");
    if (retries <= 0) {
        retries = 1;
    }
    if (alternative_) {
        alternative_->SetRetryPolicy({static_cast<unsigned short>(retries), on_fails});
        return *this;
    }
    pimpl_->retry(retries, on_fails);
    return *this;
}
Request Request::retry(short retries, bool on_fails) && { return std::move(this->retry(retries, on_fails)); }

Request& Request::unix_socket_path(utils::zstring_view path) & {
    if (alternative_) {
        alternative_->SetUnixSocketPath(path);
        return *this;
    }
    pimpl_->unix_socket_path(path);
    return *this;
}
Request Request::unix_socket_path(utils::zstring_view path) && { return std::move(this->unix_socket_path(path)); }

Request& Request::use_ipv4() & {
    if (alternative_) {
        alternative_->UseIpv4();
        return *this;
    }
    pimpl_->easy().set_ip_resolve(curl::easy::ip_resolve_v4);
    return *this;
}
Request Request::use_ipv4() && { return std::move(this->use_ipv4()); }

Request& Request::use_ipv6() & {
    if (alternative_) {
        alternative_->UseIpv6();
        return *this;
    }
    pimpl_->easy().set_ip_resolve(curl::easy::ip_resolve_v6);
    return *this;
}
Request Request::use_ipv6() && { return std::move(this->use_ipv6()); }

Request& Request::connect_to(const ConnectTo& connect_to) & {
    if (alternative_) {
        alternative_->SetConnectTo(connect_to);
        return *this;
    }
    pimpl_->connect_to(connect_to);
    return *this;
}
Request Request::connect_to(const ConnectTo& connect_to) && { return std::move(this->connect_to(connect_to)); }

Request& Request::data(std::string data) & {
    if (alternative_) {
        alternative_->SetBody(std::move(data));
        return *this;
    }
    pimpl_->data(std::move(data));
    return *this;
}
Request Request::data(std::string data) && { return std::move(this->data(std::move(data))); }

Request& Request::form(Form&& form) & {
    if (alternative_) {
        alternative_->SetForm(std::move(form));
        return *this;
    }
    pimpl_->easy().set_http_post(std::move(form).GetNative());
    pimpl_->easy().add_header(kHeaderExpect, "", curl::easy::EmptyHeaderAction::kDoNotSend);
    return *this;
}
Request Request::form(Form&& form) && { return std::move(this->form(std::move(form))); }

Request& Request::headers(const Headers& headers) & {
    CheckHeaders(pimpl_.get(), headers);
    if (alternative_) {
        for (const auto& [name, value] : headers) {
            alternative_->AddHeader(name, value);
        }
        return *this;
    }
    SetHeaders(pimpl_->easy(), headers);
    return *this;
}
Request Request::headers(const Headers& headers) && { return std::move(this->headers(headers)); }

Request& Request::headers(const std::initializer_list<std::pair<utils::zstring_view, utils::zstring_view>>& headers) & {
    CheckHeaders(pimpl_.get(), headers);
    if (alternative_) {
        for (const auto& [name, value] : headers) {
            alternative_->AddHeader(name, value);
        }
        return *this;
    }
    SetHeaders(pimpl_->easy(), headers);
    return *this;
}
Request Request::headers(const std::initializer_list<std::pair<utils::zstring_view, utils::zstring_view>>& headers) && {
    return std::move(this->headers(headers));
}

Request& Request::http_auth_type(
    HttpAuthType value,
    bool auth_only,
    utils::zstring_view user,
    utils::zstring_view password
) & {
    if (alternative_) {
        alternative_->SetHttpAuthType(value, auth_only, user, password);
        return *this;
    }
    pimpl_->http_auth_type(HttpAuthTypeToNative(value), auth_only, user, password);
    return *this;
}
Request Request::http_auth_type(
    HttpAuthType value,
    bool auth_only,
    utils::zstring_view user,
    utils::zstring_view password
) && {
    return std::move(this->http_auth_type(value, auth_only, user, password));
}

Request& Request::proxy_headers(const Headers& headers) & {
    CheckHeaders(pimpl_.get(), headers);
    if (alternative_) {
        alternative_->SetProxyHeaders(headers);
        return *this;
    }
    SetProxyHeaders(pimpl_->easy(), headers);
    return *this;
}
Request Request::proxy_headers(const Headers& headers) && { return std::move(this->proxy_headers(headers)); }

Request& Request::proxy_headers(const std::initializer_list<
                                std::pair<utils::zstring_view, utils::zstring_view>>& headers) & {
    CheckHeaders(pimpl_.get(), headers);
    if (alternative_) {
        alternative_->SetProxyHeaders(headers);
        return *this;
    }
    SetProxyHeaders(pimpl_->easy(), headers);
    return *this;
}
Request Request::proxy_headers(const std::initializer_list<std::pair<utils::zstring_view, utils::zstring_view>>& headers
) && {
    return std::move(this->proxy_headers(headers));
}

Request& Request::user_agent(utils::zstring_view value) & {
    CheckHeaderPart(pimpl_.get(), value);
    if (alternative_) {
        alternative_->SetUserAgent(value);
        return *this;
    }
    pimpl_->easy().set_user_agent(value.c_str());
    return *this;
}
Request Request::user_agent(utils::zstring_view value) && { return std::move(this->user_agent(value)); }

Request& Request::proxy(utils::zstring_view value) & {
    if (alternative_) {
        alternative_->SetProxy(value);
        return *this;
    }
    pimpl_->proxy(value);
    return *this;
}
Request Request::proxy(utils::zstring_view value) && { return std::move(this->proxy(value)); }

Request& Request::proxy_auth_type(ProxyAuthType value) & {
    if (alternative_) {
        alternative_->SetProxyAuthType(value);
        return *this;
    }
    pimpl_->proxy_auth_type(ProxyAuthTypeToNative(value));
    return *this;
}
Request Request::proxy_auth_type(ProxyAuthType value) && { return std::move(this->proxy_auth_type(value)); }

Request& Request::cookies(const Cookies& cookies) & {
    CheckHeaders(pimpl_.get(), cookies);
    if (alternative_) {
        alternative_->SetCookies(cookies);
        return *this;
    }
    SetCookies(pimpl_->easy(), cookies);
    return *this;
}
Request Request::cookies(const Cookies& cookies) && { return std::move(this->cookies(cookies)); }

Request& Request::cookies(const std::unordered_map<std::string, std::string>& cookies) & {
    CheckHeaders(pimpl_.get(), cookies);
    if (alternative_) {
        alternative_->SetCookies(cookies);
        return *this;
    }
    SetCookies(pimpl_->easy(), cookies);
    return *this;
}
Request Request::cookies(const std::unordered_map<std::string, std::string>& cookies) && {
    return std::move(this->cookies(cookies));
}

Request& Request::method(HttpMethod method) & {
    if (alternative_) {
        alternative_->SetMethod(method);
        return *this;
    }
    pimpl_->SetMethod(method);
    return *this;
}

Request Request::method(HttpMethod method) && { return std::move(this->method(method)); }

Request& Request::get() & { return method(HttpMethod::kGet); }
Request Request::get() && { return std::move(this->get()); }

Request& Request::head() & { return method(HttpMethod::kHead); }
Request Request::head() && { return std::move(this->head()); }

Request& Request::post() & { return method(HttpMethod::kPost); }
Request Request::post() && { return std::move(this->post()); }

Request& Request::put() & { return method(HttpMethod::kPut); }
Request Request::put() && { return std::move(this->put()); }

Request& Request::patch() & { return method(HttpMethod::kPatch); }
Request Request::patch() && { return std::move(this->patch()); }

Request& Request::delete_method() & { return method(HttpMethod::kDelete); }
Request Request::delete_method() && { return std::move(this->delete_method()); }

Request& Request::set_custom_http_request_method(std::string method) & {
    if (alternative_) {
        alternative_->SetCustomHttpRequestMethod(std::move(method));
        return *this;
    }
    LOG_LIMITED_WARNING()
        << "This method can cause unexpected effects in libcurl, i.e., timeouts, "
           "changing of request type. Use it only if you need to make "
           "GET-request with body.";
    pimpl_->easy().set_custom_request(method);
    return *this;
}
Request Request::set_custom_http_request_method(std::string method) && {
    return std::move(this->set_custom_http_request_method(std::move(method)));
}

Request& Request::get(std::string url) & { return get().url(std::move(url)); }
Request Request::get(std::string url) && { return std::move(this->get(std::move(url))); }

Request& Request::head(std::string url) & { return head().url(std::move(url)); }
Request Request::head(std::string url) && { return std::move(this->head(std::move(url))); }

Request& Request::post(std::string url, Form&& form) & { return this->url(std::move(url)).form(std::move(form)); }
Request Request::post(std::string url, Form&& form) && {
    return std::move(this->post(std::move(url), std::move(form)));
}

Request& Request::post(std::string url, std::string data) & {
    return this->url(std::move(url)).data(std::move(data)).post();
}
Request Request::post(std::string url, std::string data) && {
    return std::move(this->post(std::move(url), std::move(data)));
}

Request& Request::put(std::string url, std::string data) & {
    return this->url(std::move(url)).data(std::move(data)).put();
}
Request Request::put(std::string url, std::string data) && {
    return std::move(this->put(std::move(url), std::move(data)));
}

Request& Request::patch(std::string url, std::string data) & {
    return this->url(std::move(url)).data(std::move(data)).patch();
}
Request Request::patch(std::string url, std::string data) && {
    return std::move(this->patch(std::move(url), std::move(data)));
}

Request& Request::delete_method(std::string url) & { return this->url(std::move(url)).delete_method(); }
Request Request::delete_method(std::string url) && { return std::move(this->delete_method(std::move(url))); }

Request& Request::delete_method(std::string url, std::string data) & {
    return this->url(std::move(url)).data(std::move(data)).delete_method();
}
Request Request::delete_method(std::string url, std::string data) && {
    return std::move(this->delete_method(std::move(url), std::move(data)));
}

Request& Request::SetMiddlewaresList(const std::vector<utils::NotNull<MiddlewareBase*>>& middlewares) & {
    if (alternative_) {
        alternative_->SetMiddlewaresList(middlewares);
        return *this;
    }
    pimpl_->SetMiddlewaresList(middlewares);
    return *this;
}

Request& Request::SetIncompleteTlsConnectionCloseExpected(bool expect) & {
    if (alternative_) {
        alternative_->SetIncompleteTlsConnectionCloseExpected(expect);
        return *this;
    }
    pimpl_->SetIncompleteTlsConnectionCloseExpected(expect);
    return *this;
}

Request Request::SetIncompleteTlsConnectionCloseExpected(bool expect) && {
    return std::move(this->SetIncompleteTlsConnectionCloseExpected(expect));
}

Request& Request::SetLoggedUrl(std::string url) & {
    if (alternative_) {
        alternative_->SetLoggedUrl(std::move(url));
        return *this;
    }
    pimpl_->SetLoggedUrl(std::move(url));
    return *this;
}
Request Request::SetLoggedUrl(std::string url) && { return std::move(this->SetLoggedUrl(std::move(url))); }

Request& Request::SetExpectedStatusCodes(ExpectedStatusCodes status_codes) & {
    if (alternative_) {
        alternative_->SetExpectedStatusCodes(std::move(status_codes));
        return *this;
    }
    pimpl_->SetExpectedStatusCodes(std::move(status_codes));
    return *this;
}

Request Request::SetExpectedStatusCodes(ExpectedStatusCodes status_codes) && {
    return std::move(this->SetExpectedStatusCodes(std::move(status_codes)));
}

Request& Request::SetUrlTemplate(std::string url_template) & {
    if (alternative_) {
        alternative_->SetUrlTemplate(std::move(url_template));
        return *this;
    }
    pimpl_->SetUrlTemplate(std::move(url_template));
    return *this;
}

Request Request::SetUrlTemplate(std::string url_template) && {
    return std::move(this->SetUrlTemplate(std::move(url_template)));
}

Request& Request::SetDestinationMetricName(const std::string& destination) & {
    if (alternative_) {
        alternative_->SetDestinationMetricName(destination);
        return *this;
    }
    pimpl_->SetDestinationMetricName(destination);
    return *this;
}
Request Request::SetDestinationMetricName(const std::string& destination) && {
    return std::move(this->SetDestinationMetricName(destination));
}

void Request::SetTestsuiteConfig(const std::shared_ptr<const TestsuiteConfig>& config) & {
    if (alternative_) {
        alternative_->SetTestsuiteConfig(config);
        return;
    }
    pimpl_->SetTestsuiteConfig(config);
}

void Request::SetAllowedUrlsExtra(const std::vector<std::string>& urls) & {
    if (alternative_) {
        alternative_->SetAllowedUrlsExtra(urls);
        return;
    }
    pimpl_->SetAllowedUrlsExtra(urls);
}

void Request::SetDeadlinePropagationConfig(const DeadlinePropagationConfig& deadline_propagation_config) & {
    if (alternative_) {
        alternative_->SetDeadlinePropagationConfig(deadline_propagation_config);
        return;
    }
    pimpl_->SetDeadlinePropagationConfig(deadline_propagation_config);
}

Request& Request::DisableReplyDecoding() & {
    if (alternative_) {
        alternative_->DisableReplyDecoding();
        return *this;
    }
    pimpl_->DisableReplyDecoding();
    return *this;
}
Request Request::DisableReplyDecoding() && { return std::move(this->DisableReplyDecoding()); }

void Request::SetCancellationPolicy(CancellationPolicy cp) {
    if (alternative_) {
        alternative_->SetCancellationPolicy(cp);
        return;
    }
    pimpl_->SetCancellationPolicy(cp);
}

Request& Request::SetTracingManager(const tracing::TracingManagerBase& tracing_manager) & {
    if (alternative_) {
        alternative_->SetTracingManager(tracing_manager);
        return *this;
    }
    pimpl_->SetTracingManager(tracing_manager);
    return *this;
}
Request Request::SetTracingManager(const tracing::TracingManagerBase& tracing_manager) && {
    return std::move(this->SetTracingManager(tracing_manager));
}

const std::string& Request::GetUrl() const& {
    if (alternative_) {
        return alternative_->GetUrl();
    }
    return pimpl_->easy().get_original_url();
}

void Request::SetUrlUserinfoAllowed(bool allowed) {
    if (alternative_) {
        alternative_->SetUrlUserinfoAllowed(allowed);
        return;
    }
    pimpl_->easy().SetUrlUserinfoAllowed(allowed);
    if (!allowed && !GetUrl().empty()) {
        url(GetUrl());
    }
}

const std::string& Request::GetData() const& {
    if (alternative_) {
        return alternative_->GetBody();
    }
    return pimpl_->easy().get_post_data();
}

std::string Request::ExtractData() {
    if (alternative_) {
        return alternative_->ExtractBody();
    }
    return pimpl_->easy().extract_post_data();
}

void Request::SetWaitToken(utils::impl::InternalTag, utils::impl::WaitTokenStorageLock&& wait_token) {
    if (alternative_) {
        alternative_->SetWaitToken(std::move(wait_token));
        return;
    }
    pimpl_->SetWaitToken(std::move(wait_token));
}

}  // namespace clients::http

USERVER_NAMESPACE_END
