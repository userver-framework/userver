#include "format_log_message.hpp"

#include <array>
#include <chrono>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::server::impl {

namespace {

std::string Format(
    std::string_view peer,
    const std::multimap<grpc::string_ref, grpc::string_ref>& metadata = {},
    std::optional<grpc::StatusCode> code = grpc::StatusCode::OK
) {
    auto formatter = FormatLogMessage(
        metadata,
        peer,
        "service.example:443",
        std::chrono::steady_clock::now(),
        "sample.Service/Method",
        code
    );
    return std::string{std::string_view{formatter.ExtractTextLogItem().log_line}};
}

}  // namespace

TEST(FormatGrpcAccessLogMessage, ParsesPeerAddress) {
    constexpr std::array kCases{
        std::pair{"ipv4:192.0.2.1:54321", "\tip=192.0.2.1\t"},
        std::pair{"ipv6:%5B::1%5D:54321", "\tip=::1\t"},
        std::pair{"ipv6:[2001:db8::1]:54321", "\tip=2001:db8::1\t"},
        std::pair{"ipv6:2001:db8::1", "\tip=2001:db8::1\t"},
        std::pair{"unix:/tmp/service.sock", "\tip=unix:/tmp/service.sock\t"},
        std::pair{"", "\tip=-\t"},
    };

    for (const auto& [peer, expected] : kCases) {
        SCOPED_TRACE(peer);
        EXPECT_THAT(Format(peer), testing::HasSubstr(expected));
    }
}

TEST(FormatGrpcAccessLogMessage, EscapesFirstRealIpValue) {
    const auto log = Format("ipv4:192.0.2.1:54321", {{"x-real-ip", "first\tvalue"}, {"x-real-ip", "second"}});
    EXPECT_THAT(log, testing::HasSubstr("\tip=192.0.2.1\tx_real_ip=first\\tvalue\t"));
}

TEST(FormatGrpcAccessLogMessage, InterruptedCallHasHttpStatusButNoGrpcStatus) {
    const auto log = Format("ipv4:192.0.2.1:54321", {}, std::nullopt);
    EXPECT_THAT(log, testing::HasSubstr("\tstatus=200\t"));
    EXPECT_THAT(log, testing::EndsWith("\tgrpc_status=-\tgrpc_status_code=-\n"));
}

}  // namespace ugrpc::server::impl

USERVER_NAMESPACE_END
