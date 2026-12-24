#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <gmock/gmock.h>
#include <nghttp2/nghttp2.h>

#include <logging/logging_test.hpp>
#include <server/http/http_response_impl.hpp>
#include <server/http/request_handler_base.hpp>
#include <server/net/http1_connection.hpp>
#include <server/net/http2_connection.hpp>
#include <server/request/response_data_accounter.hpp>
#include <userver/engine/async.hpp>
#include <userver/engine/deadline.hpp>
#include <userver/engine/io/common.hpp>
#include <userver/engine/io/sockaddr.hpp>
#include <userver/engine/single_consumer_event.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/http/http_version.hpp>
#include <userver/logging/impl/access_tskv_log_extra_registry.hpp>
#include <userver/logging/log.hpp>
#include <userver/server/http/http_request.hpp>
#include <userver/server/http/http_response_body_stream.hpp>
#include <userver/server/request/request_config.hpp>
#include <userver/server/request/request_context.hpp>
#include <userver/utest/utest.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/fast_scope_guard.hpp>
#include <userver/utils/impl/internal_tag.hpp>
#include <userver/utils/regex.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

using namespace std::string_view_literals;

constexpr auto kExplicitFieldName = "explicit_field"sv;
constexpr auto kExplicitValue = "explicitvalue"sv;
constexpr std::string_view kQueryValues[] = {"first", "second"};
constexpr auto kUserAgent = "agent\t\"\\value"sv;
constexpr std::chrono::milliseconds kAfterStreamingDelay{100};

std::string MakeAccessLogPattern(int status, std::string_view protocol, std::string_view query) {
    return fmt::format(
        "{}{} {}{}{}{}",
        R"(\[\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}\.\d{6} [-+]\d{2}:\d{2}\] )"
        R"(example\.com 127\.0\.0\.1 "POST /access\?q=)",
        query,
        protocol,
        R"(" )",
        status,
        R"( "https://example\.com/from" "agent\\x09\\x22\\x5Cvalue" "session=abc" )"
        R"(\d+\.\d{6} - [1-9]\d* \d+\.\d{6})"
    );
}

std::string MakeAccessTskvLogPattern(int status, std::string_view protocol, std::string_view query) {
    return fmt::format(
        "{}{}{}{}{}{}{}",
        R"(tskv\t)"
        R"(timestamp=\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\t)"
        R"(timezone=[-+]\d{4}\t)"
        R"(status=)",
        status,
        R"(\tprotocol=)",
        protocol,
        R"(\t)"
        R"(method=POST\t)"
        R"(request=/access\?q=)",
        query,
        R"(\t)"
        R"(referer=https://example\.com/from\t)"
        R"(cookies=session=abc\t)"
        R"(user_agent=agent\\t"\\\\value\t)"
        R"(vhost=example\.com\t)"
        R"(ip=127\.0\.0\.1\t)"
        R"(x_forwarded_for=192\.0\.2\.1\t)"
        R"(x_real_ip=198\.51\.100\.2\t)"
        R"(upstream_http_x_yarequestid=request-id\t)"
        R"(http_host=example\.com\t)"
        R"(remote_addr=127\.0\.0\.1\t)"
        R"(request_time=\d+\.\d{3}\t)"
        R"(upstream_response_time=\d+\.\d{3})"
    );
}

void CheckAccessLogs(
    const StringStreamLogger& access_log,
    const StringStreamLogger& access_tskv_log,
    int status,
    std::string_view protocol,
    std::string_view extra_fields_pattern
) {
    logging::LogFlush(*access_log.logger);
    logging::LogFlush(*access_tskv_log.logger);
    const auto access_output = access_log.stream.str();
    const auto access_tskv_output = access_tskv_log.stream.str();

    std::string access_pattern;
    std::string tskv_pattern;
    for (const auto query : kQueryValues) {
        access_pattern += MakeAccessLogPattern(status, protocol, query);
        access_pattern += '\n';
        tskv_pattern += MakeAccessTskvLogPattern(status, protocol, query);
        tskv_pattern += extra_fields_pattern;
        tskv_pattern += '\n';
    }

    EXPECT_TRUE(utils::regex_match(access_output, utils::regex{access_pattern})) << access_output;
    EXPECT_TRUE(utils::regex_match(access_tskv_output, utils::regex{tskv_pattern})) << access_tskv_output;
}

std::string MakeHttp2Request(std::string_view query) {
    nghttp2_session_callbacks* callbacks{nullptr};
    UINVARIANT(nghttp2_session_callbacks_new(&callbacks) == 0, "Failed to create HTTP/2 callbacks");
    const utils::FastScopeGuard callbacks_guard{[&]() noexcept { nghttp2_session_callbacks_del(callbacks); }};

    nghttp2_session* session{nullptr};
    UINVARIANT(nghttp2_session_client_new(&session, callbacks, nullptr) == 0, "Failed to create HTTP/2 client");
    const utils::FastScopeGuard session_guard{[&]() noexcept { nghttp2_session_del(session); }};

    std::vector<std::pair<std::string, std::string>> headers{
        {":method", "POST"},
        {":scheme", "http"},
        {":authority", "example.com"},
        {":path", fmt::format("/access?q={}", query)},
        {"referer", "https://example.com/from"},
        {"user-agent", std::string{kUserAgent}},
        {"cookie", "session=abc"},
        {"x-forwarded-for", "192.0.2.1"},
        {"x-real-ip", "198.51.100.2"},
        {"x-yarequestid", "request-id"},
        {"content-length", "3"},
    };
    std::vector<nghttp2_nv> ng_headers;

    for (auto& [name, value] : headers) {
        ng_headers.push_back({
            reinterpret_cast<std::uint8_t*>(name.data()),
            reinterpret_cast<std::uint8_t*>(value.data()),
            name.size(),
            value.size(),
            NGHTTP2_NV_FLAG_NONE,
        });
    }

    std::string_view body = "abc";
    nghttp2_data_provider provider{};
    provider.source.ptr = &body;
    provider.read_callback =
        [](nghttp2_session*,
           std::int32_t,
           std::uint8_t* data,
           std::size_t size,
           std::uint32_t* flags,
           nghttp2_data_source* source,
           void*) -> ssize_t {
        auto& remaining = *static_cast<std::string_view*>(source->ptr);
        const auto bytes = std::min(size, remaining.size());
        std::memcpy(data, remaining.data(), bytes);
        remaining.remove_prefix(bytes);

        if (remaining.empty()) {
            *flags |= NGHTTP2_DATA_FLAG_EOF;
        }

        return bytes;
    };

    UINVARIANT(nghttp2_submit_settings(session, NGHTTP2_FLAG_NONE, nullptr, 0) == 0, "Failed to submit SETTINGS");
    UINVARIANT(
        nghttp2_submit_request(session, nullptr, ng_headers.data(), ng_headers.size(), &provider, nullptr) > 0,
        "Failed to submit HTTP/2 request"
    );

    std::string request;
    const auto append_frames = [&] {
        const std::uint8_t* data{nullptr};

        while (const auto size = nghttp2_session_mem_send(session, &data)) {
            UINVARIANT(size > 0, "Failed to serialize HTTP/2 frames");
            request.append(reinterpret_cast<const char*>(data), size);
        }
    };
    append_frames();

    // Ask the connection to close after this request's response, without a keep-alive timeout.
    UINVARIANT(
        nghttp2_submit_goaway(session, NGHTTP2_FLAG_NONE, 0, NGHTTP2_NO_ERROR, nullptr, 0) == 0,
        "Failed to submit GOAWAY"
    );
    append_frames();
    return request;
}

struct AccessLogTestCase {
    std::string name;
    logging::impl::AccessTskvLogExtraRegistry access_tskv_registry;
    std::string_view extra_fields_pattern;
    std::string_view extra_fields_on_exception_pattern;
};

auto GetAccessLogTestCases() {
    return testing::Values(
        AccessLogTestCase{"Empty", {}, "", ""},
        AccessLogTestCase{
            "Configured",
            logging::impl::AccessTskvLogExtraRegistry{std::vector<logging::impl::AccessTskvLogFieldConfig>{
                {.field_name = std::string{kExplicitFieldName}},
                {.field_name = "late_field"},
                {.field_name = "default_field"},
            }},
            R"(\texplicit_field=explicitvalue)"
            R"(\tlate_field=latevalue)"
            R"(\tdefault_field=-)",
            R"(\texplicit_field=explicitvalue)"
            R"(\tlate_field=-)"
            R"(\tdefault_field=-)",
        }
    );
}

enum class ResponseMode { kBuffered, kStreamed };
enum class HandlerMode { kNormal, kThrowBeforeLateField };

class AccessLogSocketMock : public engine::io::RwBase {
public:
    AccessLogSocketMock() { SetReadableAwaitableToken(readable_.GetAwaitableToken()); }

    explicit AccessLogSocketMock(engine::SingleConsumerEvent& readable) {
        SetReadableAwaitableToken(readable.GetAwaitableToken());
    }

    MOCK_METHOD(bool, IsValid, (), (const, override));
    MOCK_METHOD(bool, WaitReadable, (engine::Deadline), (override));
    MOCK_METHOD(bool, WaitWriteable, (engine::Deadline), (override));
    MOCK_METHOD(std::size_t, ReadSome, (void*, std::size_t, engine::Deadline), (override));
    MOCK_METHOD(std::size_t, ReadAll, (void*, std::size_t, engine::Deadline), (override));
    MOCK_METHOD(std::size_t, WriteAll, (const void*, std::size_t, engine::Deadline), (override));

private:
    // After consuming the request, no more data arrives while the handler is running.
    engine::SingleConsumerEvent readable_{engine::SingleConsumerEvent::NoAutoReset{}};
};

class AccessLogRequestHandler final : public server::http::RequestHandlerBase {
public:
    AccessLogRequestHandler(
        const logging::impl::AccessTskvLogExtraRegistry& access_tskv_registry,
        ResponseMode response_mode,
        HandlerMode handler_mode,
        logging::TextLoggerPtr access_logger,
        logging::TextLoggerPtr access_tskv_logger
    )
        : access_tskv_registry_(access_tskv_registry),
          response_mode_(response_mode),
          handler_mode_(handler_mode),
          access_logger_(std::move(access_logger)),
          access_tskv_logger_(std::move(access_tskv_logger))
    {}

    engine::TaskWithResult<void> StartRequestTask(std::shared_ptr<server::http::HttpRequest> request) const override {
        return engine::AsyncNoTracing([this, request = std::move(request)] {
            auto& context = request->GetContext(utils::impl::InternalTag{});
            const utils::FastScopeGuard reset_handler_data{[&context]() noexcept {
                context.ResetHandlerData(utils::impl::InternalTag{});
            }};
            auto& access_tskv_log_extra = context.GetAccessTskvLogExtra();
            access_tskv_log_extra.AddField(access_tskv_registry_.GetFieldKey(kExplicitFieldName), kExplicitValue);

            auto& response = server::http::GetHttpResponseImpl(*request);
            response.SetStatusOk();

            if (response_mode_ == ResponseMode::kStreamed) {
                {
                    server::http::ResponseBodyStream stream{response};
                    stream.SetEndOfHeaders();
                    stream.PushBodyChunk("ok", engine::Deadline{});
                }

                // Close the body stream before waiting to model middleware work after sending the response.
                // SleepFor ignores cancellation requested by the request task's destructor.
                engine::SleepFor(kAfterStreamingDelay);
            } else {
                response.SetData("ok");
            }

            if (handler_mode_ == HandlerMode::kThrowBeforeLateField) {
                response.SetReady();
                throw std::runtime_error("Test handler failure");
            }

            access_tskv_log_extra.AddField(access_tskv_registry_.GetFieldKey("late_field"), "latevalue");
            response.SetReady();
        });
    }

    const server::http::HandlerInfoIndex& GetHandlerInfoIndex() const override { return handler_info_index_; }
    const logging::TextLoggerPtr& LoggerAccess() const noexcept override { return access_logger_; }
    const logging::TextLoggerPtr& LoggerAccessTskv() const noexcept override { return access_tskv_logger_; }
    const logging::impl::AccessTskvLogExtraRegistry& GetAccessTskvLogExtraRegistry() const override {
        return access_tskv_registry_;
    }

private:
    const logging::impl::AccessTskvLogExtraRegistry& access_tskv_registry_;
    const ResponseMode response_mode_;
    const HandlerMode handler_mode_;
    const logging::TextLoggerPtr access_logger_;
    const logging::TextLoggerPtr access_tskv_logger_;
    server::http::HandlerInfoIndex handler_info_index_;
};

void ProcessHttp1Request(const AccessLogRequestHandler& handler, std::string_view query) {
    const auto request = fmt::format(
        "POST /access?q={} HTTP/1.1\r\n"
        "Host: example.com\r\n"
        "Connection: close\r\n"
        "Referer: https://example.com/from\r\n"
        "User-Agent: {}\r\n"
        "Cookie: session=abc\r\n"
        "X-Forwarded-For: 192.0.2.1\r\n"
        "X-Real-IP: 198.51.100.2\r\n"
        "X-YaRequestId: request-id\r\n"
        "Content-Length: 3\r\n\r\n"
        "abc",
        query,
        kUserAgent
    );
    auto socket = std::make_unique<testing::NiceMock<AccessLogSocketMock>>();
    ON_CALL(*socket, WaitReadable(testing::_)).WillByDefault(testing::Return(true));
    ON_CALL(*socket, ReadSome(testing::_, testing::_, testing::_))
        .WillByDefault([remaining = std::string_view{request}](void* data, std::size_t size, engine::Deadline) mutable {
            const auto bytes = std::min(size, remaining.size());
            std::memcpy(data, remaining.data(), bytes);
            remaining.remove_prefix(bytes);
            return bytes;
        });
    ON_CALL(*socket, WriteAll(testing::_, testing::_, testing::_)).WillByDefault(testing::ReturnArg<1>());

    const server::net::ConnectionConfig connection_config;
    const server::request::HttpRequestConfig request_config;
    server::net::Stats stats;
    server::request::ResponseDataAccounter accounter;
    server::net::Http1Connection connection{
        connection_config,
        request_config,
        std::move(socket),
        engine::io::Sockaddr::MakeIPv4LoopbackAddress(),
        engine::io::Sockaddr{},
        handler,
        stats,
        accounter,
    };

    connection.Process();
}

void ProcessHttp2Request(const AccessLogRequestHandler& handler, std::string_view query) {
    const auto request = MakeHttp2Request(query);
    engine::SingleConsumerEvent readable{engine::SingleConsumerEvent::NoAutoReset{}};
    readable.Send();
    auto socket = std::make_unique<testing::NiceMock<AccessLogSocketMock>>(readable);
    ON_CALL(*socket, WaitReadable(testing::_)).WillByDefault(testing::Return(true));
    ON_CALL(*socket, ReadSome(testing::_, testing::_, testing::_))
        .WillByDefault([remaining = std::string_view{request},
                        &readable](void* data, std::size_t size, engine::Deadline) mutable {
            // Keep frames readable after the connection has consumed the protocol preface.
            const auto bytes = std::min({size, remaining.size(), std::size_t{NGHTTP2_CLIENT_MAGIC_LEN}});
            std::memcpy(data, remaining.data(), bytes);
            remaining.remove_prefix(bytes);

            if (remaining.empty()) {
                readable.Reset();
            }

            return bytes;
        });
    ON_CALL(*socket, WriteAll(testing::_, testing::_, testing::_)).WillByDefault(testing::ReturnArg<1>());

    server::net::ConnectionConfig connection_config;
    connection_config.http_version = USERVER_NAMESPACE::http::HttpVersion::k2;
    const server::request::HttpRequestConfig request_config;
    server::net::Stats stats;
    server::request::ResponseDataAccounter accounter;
    server::net::Http2Connection connection{
        connection_config,
        request_config,
        std::move(socket),
        engine::io::Sockaddr::MakeIPv4LoopbackAddress(),
        engine::io::Sockaddr{},
        handler,
        stats,
        accounter,
    };

    connection.Process();
}

using Http1AccessLog = testing::TestWithParam<std::tuple<AccessLogTestCase, ResponseMode, HandlerMode>>;
using Http2AccessLog = testing::TestWithParam<std::tuple<AccessLogTestCase, HandlerMode>>;

}  // namespace

UTEST_P(Http1AccessLog, FieldsAndEscaping) {
    const auto& [test_case, response_mode, handler_mode] = GetParam();
    const auto expected_status =
        handler_mode == HandlerMode::kThrowBeforeLateField && response_mode == ResponseMode::kBuffered ? 500 : 200;
    const auto extra_fields_pattern =
        handler_mode == HandlerMode::kThrowBeforeLateField
            ? test_case.extra_fields_on_exception_pattern
            : test_case.extra_fields_pattern;

    const auto access_log = MakeNamedStreamLogger("access", logging::Format::kRaw);
    const auto access_tskv_log = MakeNamedStreamLogger("access-tskv", logging::Format::kRaw);
    const AccessLogRequestHandler
        handler{test_case.access_tskv_registry, response_mode, handler_mode, access_log.logger, access_tskv_log.logger};

    for (const auto query : kQueryValues) {
        ProcessHttp1Request(handler, query);
    }

    CheckAccessLogs(access_log, access_tskv_log, expected_status, R"(HTTP/1\.1)", extra_fields_pattern);
}

UTEST_P(Http2AccessLog, FieldsAndEscaping) {
    const auto& [test_case, handler_mode] = GetParam();
    const auto extra_fields_pattern =
        handler_mode == HandlerMode::kThrowBeforeLateField
            ? test_case.extra_fields_on_exception_pattern
            : test_case.extra_fields_pattern;

    const auto access_log = MakeNamedStreamLogger("access", logging::Format::kRaw);
    const auto access_tskv_log = MakeNamedStreamLogger("access-tskv", logging::Format::kRaw);
    const AccessLogRequestHandler handler{
        test_case.access_tskv_registry,
        ResponseMode::kBuffered,
        handler_mode,
        access_log.logger,
        access_tskv_log.logger
    };

    for (const auto query : kQueryValues) {
        ProcessHttp2Request(handler, query);
    }

    CheckAccessLogs(access_log, access_tskv_log, 200, R"(HTTP/2\.0)", extra_fields_pattern);
}

INSTANTIATE_UTEST_SUITE_P(
    ExtraFields,
    Http1AccessLog,
    testing::Combine(
        GetAccessLogTestCases(),
        testing::Values(ResponseMode::kBuffered, ResponseMode::kStreamed),
        testing::Values(HandlerMode::kNormal, HandlerMode::kThrowBeforeLateField)
    ),
    [](const testing::TestParamInfo<Http1AccessLog::ParamType>& info) {
        const auto& test_case = std::get<0>(info.param);
        const auto response_mode = std::get<1>(info.param);
        const auto handler_mode = std::get<2>(info.param);
        return fmt::format(
            "{}{}{}",
            test_case.name,
            response_mode == ResponseMode::kStreamed ? "Streamed" : "Buffered",
            handler_mode == HandlerMode::kThrowBeforeLateField ? "Exception" : "Normal"
        );
    }
);

INSTANTIATE_UTEST_SUITE_P(
    ExtraFields,
    Http2AccessLog,
    testing::Combine(
        GetAccessLogTestCases(),
        testing::Values(HandlerMode::kNormal, HandlerMode::kThrowBeforeLateField)
    ),
    [](const testing::TestParamInfo<Http2AccessLog::ParamType>& info) {
        const auto& test_case = std::get<0>(info.param);
        const auto handler_mode = std::get<1>(info.param);
        return fmt::format(
            "{}{}",
            test_case.name,
            handler_mode == HandlerMode::kThrowBeforeLateField ? "Exception" : "Normal"
        );
    }
);

USERVER_NAMESPACE_END
