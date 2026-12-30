#include <userver/clients/http/client.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <ctime>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <userver/clients/http/client_core.hpp>
#include <userver/clients/http/client_with_middlewares.hpp>
#include <userver/clients/http/config.hpp>
#include <userver/engine/deadline.hpp>
#include <userver/engine/io/socket.hpp>
#include <userver/engine/run_standalone.hpp>
#include <userver/engine/single_consumer_event.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/engine/task/cancel.hpp>
#include <userver/engine/task/current_task.hpp>
#include <userver/engine/task/task_with_result.hpp>
#include <userver/fs/read.hpp>
#include <userver/logging/log.hpp>
#include <userver/utils/async.hpp>
#include <userver/utils/impl/internal_tag.hpp>
#include <userver/utest/http_client.hpp>
#include <userver/utest/http_server_mock.hpp>
#include <userver/utest/simple_server.hpp>
#include <userver/utest/stress.hpp>
#include <userver/utest/utest.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

using HttpResponse = utest::SimpleServer::Response;
using HttpRequest = utest::SimpleServer::Request;

constexpr auto kSmallTimeout = std::chrono::milliseconds{50};

// Experimentally approved limit for ~3Gb RSS
constexpr auto kMaxParallelRequests = 10'000;

constexpr char kTestData[] = "Test Data";

struct Callback {
    HttpResponse operator()(const HttpRequest& request) {
        LOG_INFO() << "HTTP Server receive: " << request;

        engine::InterruptibleSleepFor(kSmallTimeout);

        return {
            fmt::format("HTTP/1.1 {} OK\r\nContent-Length: ", code) + "4096\r\n\r\n" + std::string(4096, '@'),
            HttpResponse::kWriteAndClose
        };
    }

    int code;
};

using LoadClock = std::chrono::steady_clock;
constexpr std::size_t kLoadWorkerThreads = 4;
constexpr std::size_t kLoadMultiHandles = 8;
constexpr std::size_t kLoadConcurrency = 16;
constexpr std::size_t kWarmupRequestsPerWorker = 100;
constexpr std::size_t kMeasuredRequestsPerWorker = 2000;

void RunEventLoopLoad(
    clients::http::ClientCore& client,
    const std::string& url,
    std::vector<LoadClock::duration>& latencies
) {
    const auto requests_per_worker = latencies.size() / kLoadConcurrency;
    std::vector<engine::TaskWithResult<void>> workers;
    workers.reserve(kLoadConcurrency);
    for (std::size_t worker = 0; worker < kLoadConcurrency; ++worker) {
        workers.push_back(utils::Async("http-client-event-loop-load", [&, worker] {
            for (std::size_t request = 0; request < requests_per_worker; ++request) {
                const auto start = LoadClock::now();
                const auto response =
                    client.CreateRequest().get(url).retry(1).timeout(std::chrono::seconds{5}).perform();
                latencies[worker * requests_per_worker + request] = LoadClock::now() - start;
                if (!response->IsOk()) {
                    throw std::runtime_error(
                        fmt::format("Unexpected HTTP status {}", static_cast<int>(response->status_code()))
                    );
                }
            }
        }));
    }
    for (auto& worker : workers) {
        worker.Get();
    }
}

struct EventLoopLoadConfig {
    const char* name;
    std::size_t runtime_io_threads;
    bool use_shared_event_loop;
    bool mixed_load{false};
};

std::vector<LoadClock::duration> MeasureTcpEcho(
    const utest::SimpleServer& server,
    engine::SingleConsumerEvent& stop
) {
    auto address = engine::io::Sockaddr::MakeIPv4LoopbackAddress();
    address.SetPort(server.GetPort());
    engine::io::Socket socket{address.Domain(), engine::io::SocketType::kTcp};
    socket.Connect(address, engine::Deadline::FromDuration(std::chrono::seconds{5}));

    std::vector<LoadClock::duration> samples;
    while (!stop.IsReady() && !engine::current_task::IsCancelRequested()) {
        constexpr char kPing = 'p';
        char reply = 0;
        const auto start = LoadClock::now();
        const auto deadline = engine::Deadline::FromDuration(std::chrono::seconds{5});
        if (socket.SendAll(&kPing, sizeof(kPing), deadline) != sizeof(kPing) ||
            socket.RecvAll(&reply, sizeof(reply), deadline) != sizeof(reply) || reply != kPing) {
            throw std::runtime_error("Unexpected TCP echo response");
        }
        samples.push_back(LoadClock::now() - start);
        if (stop.WaitForEventFor(std::chrono::milliseconds{1})) {
            break;
        }
    }
    return samples;
}

double P99Milliseconds(std::vector<LoadClock::duration>& samples) {
    std::sort(samples.begin(), samples.end());
    const auto index = (samples.size() * 99 + 99) / 100 - 1;
    return std::chrono::duration<double, std::milli>{samples[index]}.count();
}

void PrintProcessThreadCount([[maybe_unused]] engine::TaskProcessor& fs_task_processor) {
#ifdef __linux__
    const auto status = fs::ReadFileContents(fs_task_processor, "/proc/self/status");
    const auto threads = status.find("\nThreads:");
    if (threads != std::string::npos) {
        const auto end = status.find('\n', threads + 1);
        fmt::print("{}\n", status.substr(threads + 1, end - threads - 1));
        return;
    }
#endif
    fmt::print("Threads: unavailable\n");
}

void MeasureEventLoopLoad(const EventLoopLoadConfig& config) {
    const utest::HttpServerMock server{[](const auto&) -> utest::HttpServerMock::HttpResponse {
        return {200, {}, "ok"};
    }};
    auto& fs_task_processor = engine::current_task::GetBlockingTaskProcessor();
    clients::http::ClientSettings settings;
    settings.io_threads = kLoadMultiHandles;
    settings.use_shared_event_loop = config.use_shared_event_loop;
    clients::http::ClientCore client{utils::impl::InternalTag{}, settings, fs_task_processor};
    const auto url = server.GetBaseUrl();

    std::vector<LoadClock::duration> warmup(kLoadConcurrency * kWarmupRequestsPerWorker);
    RunEventLoopLoad(client, url, warmup);

    fmt::print(
        "mode={} runtime_io_threads={} dedicated_http_io_threads={} multi_handles={} worker_threads={}\n",
        config.name,
        config.runtime_io_threads,
        config.use_shared_event_loop ? 0 : kLoadMultiHandles,
        kLoadMultiHandles,
        kLoadWorkerThreads
    );
    PrintProcessThreadCount(fs_task_processor);

    std::optional<utest::SimpleServer> echo_server;
    if (config.mixed_load) {
        echo_server.emplace([](const auto& request) -> utest::SimpleServer::Response {
            return {request, utest::SimpleServer::Response::kWriteAndContinue};
        });
    }
    std::vector<LoadClock::duration> latencies(kLoadConcurrency * kMeasuredRequestsPerWorker);
    engine::SingleConsumerEvent stop_echo{engine::SingleConsumerEvent::NoAutoReset{}};
    engine::TaskWithResult<std::vector<LoadClock::duration>> echo_task;
    const auto cpu_start = std::clock();
    const auto start = LoadClock::now();
    if (echo_server) {
        echo_task = utils::Async("tcp-echo-probe", [&] { return MeasureTcpEcho(*echo_server, stop_echo); });
    }
    RunEventLoopLoad(client, url, latencies);
    const auto elapsed = std::chrono::duration<double>{LoadClock::now() - start}.count();
    const auto cpu_end = std::clock();

    if (echo_task.IsValid()) {
        stop_echo.Send();
        auto echo_samples = echo_task.Get();
        if (echo_samples.empty()) {
            throw std::runtime_error("No TCP echo samples collected during HTTP load");
        }
        fmt::print("tcp_samples={} tcp_p99_ms={:.3f}\n", echo_samples.size(), P99Milliseconds(echo_samples));
    }
    fmt::print(
        "requests={} concurrency={} req/s={:.1f} p99_ms={:.3f}\n",
        latencies.size(),
        kLoadConcurrency,
        latencies.size() / elapsed,
        P99Milliseconds(latencies)
    );
    if (cpu_start != std::clock_t{-1} && cpu_end != std::clock_t{-1}) {
        const auto cpu_seconds = static_cast<double>(cpu_end - cpu_start) / CLOCKS_PER_SEC;
        fmt::print("cpu_seconds={:.3f} cpu_percent={:.1f}\n", cpu_seconds, 100 * cpu_seconds / elapsed);
    }
}

class HttpClientEventLoopLoad : public ::testing::TestWithParam<EventLoopLoadConfig> {};

TEST_P(HttpClientEventLoopLoad, DISABLED_Measure) {
    const auto& config = GetParam();
    engine::TaskProcessorPoolsConfig pools_config;
    pools_config.ev_threads_num = config.runtime_io_threads;
    engine::RunStandalone(kLoadWorkerThreads, pools_config, [&] { MeasureEventLoopLoad(config); });
}

INSTANTIATE_TEST_SUITE_P(
    ReleaseComparison,
    HttpClientEventLoopLoad,
    ::testing::Values(
        EventLoopLoadConfig{"Dedicated", 1, false},
        EventLoopLoadConfig{"Shared1", 1, true},
        EventLoopLoadConfig{"Shared2", 2, true},
        EventLoopLoadConfig{"Shared4", 4, true},
        EventLoopLoadConfig{"Shared8", 8, true},
        EventLoopLoadConfig{"DedicatedMixed4", 4, false, true},
        EventLoopLoadConfig{"SharedMixed4", 4, true, true}
    ),
    [](const ::testing::TestParamInfo<EventLoopLoadConfig>& info) { return std::string{info.param.name}; }
);

}  // namespace

template <typename Client>
void FireLoop(Client& client, const utest::SimpleServer& server)
{
    for (auto _ : utest::StressLoop()) {
        if (client.GetActiveRequestCountDebug() < kMaxParallelRequests) {
            for (unsigned i = 0; i < 500; ++i) {
                client.CreateRequest()
                    .post(server.GetBaseUrl(), kTestData)
                    .retry(3)
                    .timeout(kSmallTimeout)
                    .async_perform()
                    .Detach();  // Do not do like this in production code!
            }
        }
        engine::SleepFor(std::chrono::microseconds(1));
    }
}

UTEST(HttpClientStress, DISABLED_IN_ASAN_TEST_NAME(PostShutdownWithPendingRequestCore)) {
    const utest::SimpleServer http_server{Callback{200}};
    FireLoop(*utest::impl::CreateHttpClientCore(), http_server);
}

UTEST(HttpClientStress, DISABLED_IN_ASAN_TEST_NAME(PostShutdownWithPendingRequestCoreRetries)) {
    const utest::SimpleServer http_server{Callback{500}};
    FireLoop(*utest::impl::CreateHttpClientCore(), http_server);
}

UTEST(HttpClientStress, DISABLED_IN_ASAN_TEST_NAME(PostShutdownWithPendingRequestRetries)) {
    const utest::SimpleServer http_server{Callback{500}};
    FireLoop(*utest::impl::CreateHttpClientWithMiddlewares(), http_server);
}

USERVER_NAMESPACE_END
