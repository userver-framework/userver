#include "format_log_message.hpp"

#include <iterator>
#include <string>

#include <fmt/format.h>

#include <userver/logging/impl/logger_base.hpp>
#include <userver/logging/timestamp.hpp>
#include <userver/utils/encoding/tskv.hpp>

#include <userver/ugrpc/impl/to_string.hpp>
#include <userver/ugrpc/status_codes.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::server::impl {

namespace {

constexpr int kGrpcHttpStatus = 200;
constexpr std::string_view kGrpcHttpProtocol = "HTTP/2.0";
constexpr std::string_view kGrpcHttpMethod = "POST";

std::string EscapeForAccessTskvLog(std::string_view str) {
    if (str.empty()) {
        return "-";
    }

    std::string encoded_str;
    EncodeTskv(encoded_str, str, utils::encoding::EncodeTskvMode::kValue);
    return encoded_str;
}

std::string_view ParsePeer(std::string_view peer) {
    static constexpr std::string_view kIpv4Prefix = "ipv4:";
    static constexpr std::string_view kIpv6Prefix = "ipv6:";
    static constexpr std::string_view kEncodedIpv6OpenBracket = "%5B";
    static constexpr std::string_view kEncodedIpv6CloseBracket = "%5D";

    if (peer.starts_with(kIpv4Prefix)) {
        const auto host_port = peer.substr(kIpv4Prefix.size());
        const auto port_separator = host_port.rfind(':');
        return host_port.substr(0, port_separator);
    }

    if (!peer.starts_with(kIpv6Prefix)) {
        return peer;
    }

    const auto host_port = peer.substr(kIpv6Prefix.size());
    if (host_port.starts_with(kEncodedIpv6OpenBracket)) {
        const auto close_bracket = host_port.find(kEncodedIpv6CloseBracket, kEncodedIpv6OpenBracket.size());
        if (close_bracket != std::string_view::npos) {
            return host_port.substr(kEncodedIpv6OpenBracket.size(), close_bracket - kEncodedIpv6OpenBracket.size());
        }
    }

    if (host_port.starts_with('[')) {
        const auto close_bracket = host_port.find(']', 1);
        if (close_bracket != std::string_view::npos) {
            return host_port.substr(1, close_bracket - 1);
        }
    }

    return host_port;
}

std::string_view GetMetadata(const std::multimap<grpc::string_ref, grpc::string_ref>& metadata, grpc::string_ref key) {
    const auto [first, last] = metadata.equal_range(key);
    return first == last ? std::string_view{} : ugrpc::impl::ToStringView(first->second);
}

}  // namespace

logging::impl::LogExtraTskvFormatter FormatLogMessage(
    const std::multimap<grpc::string_ref, grpc::string_ref>& metadata,
    std::string_view peer,
    std::string_view authority,
    std::chrono::steady_clock::time_point start_time,
    std::string_view call_name,
    std::optional<grpc::StatusCode> code
) {
    const auto user_agent = GetMetadata(metadata, "user-agent");
    const auto x_real_ip = GetMetadata(metadata, "x-real-ip");
    const auto ip = ParsePeer(peer);

    const auto elapsed = std::chrono::steady_clock::now() - start_time;
    const auto start_system_time =
        std::chrono::system_clock::now() - std::chrono::duration_cast<std::chrono::system_clock::duration>(elapsed);
    const auto request_time = std::chrono::duration_cast<std::chrono::milliseconds>(elapsed);
    const auto request_time_seconds = std::chrono::duration_cast<std::chrono::seconds>(request_time);
    const auto request_time_milliseconds = request_time - request_time_seconds;

    logging::impl::LogExtraTskvFormatter formatter(logging::Format::kRaw);

    fmt::format_to(
        std::back_inserter(formatter.GetTextLogItem().log_line),
        "\ttimestamp={}"
        "\ttimezone=+0000"
        "\tstatus={}"
        "\tprotocol={}"
        "\tmethod={}"
        "\trequest={}"
        "\tuser_agent={}"
        "\tvhost={}"
        "\tip={}"
        "\tx_real_ip={}"
        "\trequest_time={}.{:0>3}"
        "\tupstream_response_time={}.{:0>3}"
        "\tgrpc_status={}"
        "\tgrpc_status_code={}",
        logging::GetCurrentGMTimeString(start_system_time).ToStringView(),
        kGrpcHttpStatus,
        kGrpcHttpProtocol,
        kGrpcHttpMethod,
        EscapeForAccessTskvLog(call_name),
        EscapeForAccessTskvLog(user_agent),
        EscapeForAccessTskvLog(authority),
        EscapeForAccessTskvLog(ip),
        EscapeForAccessTskvLog(x_real_ip),
        request_time_seconds.count(),
        request_time_milliseconds.count(),
        // TODO remove, this is for safe migration from old access log parsers.
        request_time_seconds.count(),
        request_time_milliseconds.count(),
        code.has_value() ? std::to_string(static_cast<int>(*code)) : "-",
        code.has_value() ? ToString(*code) : "-"
    );

    return formatter;
}

}  // namespace ugrpc::server::impl

USERVER_NAMESPACE_END
