#include <ugrpc/server/impl/format_log_message.hpp>

#include <chrono>
#include <map>
#include <string_view>

#include <userver/utils/assert.hpp>

#include <benchmark/benchmark.h>

using namespace std::chrono_literals;

USERVER_NAMESPACE_BEGIN

void FormatLogMessage(benchmark::State& state) {
    const std::multimap<grpc::string_ref, grpc::string_ref> metadata = {
        {"user-agent", "grpc-go/1.45.0"},
        {"x-real-ip", "203.0.113.42"},
    };
    const auto start_time = std::chrono::steady_clock::now() - 42s;
    const auto format = [&] {
        return ugrpc::server::impl::FormatLogMessage(
            metadata,
            "ipv6:%5B2001:db8::1%5D:8080",
            "service.example:443",
            start_time,
            "hello.HelloService/SayHello",
            grpc::StatusCode::OK
        );
    };

    // NOLINTNEXTLINE(clang-analyzer-deadcode.DeadStores)
    for (auto _ : state) {
        auto result = format();
        benchmark::DoNotOptimize(result);
    }

    auto result = format();
    const std::string_view line{result.ExtractTextLogItem().log_line};
    UINVARIANT(line.starts_with("tskv\ttimestamp="), "Missing TSKV timestamp");
    UINVARIANT(
        line.find("\ttimezone=+0000\tstatus=200\tprotocol=HTTP/2.0\tmethod=POST"
                  "\trequest=hello.HelloService/SayHello\tuser_agent=grpc-go/1.45.0"
                  "\tvhost=service.example:443\tip=2001:db8::1\tx_real_ip=203.0.113.42"
                  "\trequest_time=") != std::string_view::npos,
        "Unexpected access log request fields"
    );
    UINVARIANT(line.ends_with("\tgrpc_status=0\tgrpc_status_code=OK\n"), "Unexpected gRPC status fields");
}

BENCHMARK(FormatLogMessage);

USERVER_NAMESPACE_END
