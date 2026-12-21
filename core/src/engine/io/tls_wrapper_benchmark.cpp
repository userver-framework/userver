#include <benchmark/benchmark.h>

#include <openssl/bio.h>

#include <time.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <string>
#include <vector>

#include <userver/engine/async.hpp>
#include <userver/engine/io/socket.hpp>
#include <userver/engine/io/tls_wrapper.hpp>
#include <userver/engine/run_standalone.hpp>
#include <userver/engine/single_consumer_event.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/engine/task/cancel.hpp>

#include <engine/io/tests/net_listener.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

namespace io = engine::io;
using Deadline = engine::Deadline;
using TcpListener = engine::io::tests::TcpListener;

// Certificates for testing were generated via the following command:
// openssl req -x509 -sha256 -nodes -newkey rsa:2048
//    -days 3650 -subj '/CN=tlswrapper_test'
//    -keyout testing_priv.key -out testing_cert.crt
//
// NOTE: Ubuntu 20.04 requires RSA of at least 2048 length

constexpr auto key = R"(-----BEGIN PRIVATE KEY-----
MIIEvQIBADANBgkqhkiG9w0BAQEFAASCBKcwggSjAgEAAoIBAQC/yvHZDWFPnDJQ
/1NCDvmj2n3osGSv9+Hl1Caguv5IHSwn8XihcGiPHmm6NFEMU1dZjgUVaZ39nIka
adUI+7dP6SKOYygjtJnJpCNDRKdvO3Axz31gO9DUnOdu7unn4q1ydIYM6To/cwWz
shYFxoGEGwJzIKp93aRX0qMbz3HlUMVlo9tgwflmU4Qm1nYktJVLbsGsUcVPMB3J
+HJq7ciGFs70JH2O6OAISPdSy0+kUhv2u8zN8fRMBMRxn56ZrW66Vyj1C57uJxoW
9U8oEx+U27/YHY/BhmtkViIF+2snH6/cYv4mBliSfWeihBgVhG/IgCI48z7leWLv
0/zFmOtzAgMBAAECggEADU9EIU/wZNnuE/jkCj2HzXsoKbG0CxIktxJV6+mOI+sC
WXNEb8+hMe1mYOmohjZyZWCZsba2pBbs3MxjYFA3lHAVWdQ/wNqToY6mc9Cb3fg9
/PbtOHRuNZL97JDf4pu0dbDobJTy2dxdlO7S4Gu6KTTGor6tljZ/ZSjU8OUgfk1R
wPma33f7z4M03ZzcM0u3i5D+4oD39hFMrNQITk8lv8u0Ha+C8VP6Sov8UKOQ4G2m
kyUs3SGLlmHOIkaIZ2+AfhLvk5b/WgreprObKYJww0PSzFjaIBIdfMBVNieI8aqW
1Qn2FDTras+afjJTTL9exrlP40XJqjvCQtd2O6UtYQKBgQDzo5eDUjGjBo/amOTg
gcgj2yH/sUs0j4Rs5rJ2oqFT45HrGP2JfhMUSlw4uyDFBbaoMzpYOr9S/a+zu+rs
fAZboXdkoD6HcsG29tfsVK+3ZWKlgLm4T2fP7PlxH7wyVqYIqjRKLIXxGYzFjOZO
y4SEoCk0KfxbXQZ5hW1YyoMHRQKBgQDJhffdD/qmjqbSQt7LcH5oeQzmtXYaXzvc
OQRmX6ICxDXdst7eZ1riHXyukkTpaODbEIW7mAP7mMejuxJvImLbZTvDEDWfapwP
gUEUonCQKrY6h14S1Z/CCAiZHkStJrxFRmbQ5b6RXcBgdpyTh4qj5BzrGTooNClC
NH3+/kVXVwKBgCToe2NhaDOSIuiykLmR74e/An+BlCr6Ms1shUyDhnz21HwQ5ReX
CbzhJudRMb2nB+yjFguXmrQvyhYoOYZpo2zuIPAVdmN+duoIqt0aVyQpL7Byt6+8
F7Xf6EnCzPezOKPHZPR3mjLT9AdZOOpm2kRdHuDQG3KbvQdbtxzkUMUhAoGBALNb
IHcHObXzUFXiXhgCTv78fZb3+d0O1V/y/w9+HdsIdkiSYfjfU+vbApT8aYizZyyR
T/TeHu1V1JjMbmOq3wEU4FODobX4VF0YVKvgxv4IhZch04A/0KgILl7YqZbR2s5t
EiTp1Onb3tP7vO8wuxuScoprMW+GvRHHVjwUYfKRAoGAST1MbnT/Wc3HIkI6qOiP
iFqpu4U7AJm9ym/Zc61auoSBKhkWRIcf0sIaQbkH3gOFUKKGmvZ8D2fOn1fco2z+
QXz1smGbGr3A2/scVwRYLef1F/XUHPr85vu0REEtLpizBNGD1D4iViAJk54yRGb2
sWkERQknCgvHIs2c40/YZOE=
-----END PRIVATE KEY-----)";

constexpr auto cert = R"(-----BEGIN CERTIFICATE-----
MIIDFTCCAf2gAwIBAgIUPx6k27O6Tf4me1RyBQ/FWhsn364wDQYJKoZIhvcNAQEL
BQAwGjEYMBYGA1UEAwwPdGxzd3JhcHBlcl90ZXN0MB4XDTIyMDIxNzE3NTMwN1oX
DTMyMDIxNTE3NTMwN1owGjEYMBYGA1UEAwwPdGxzd3JhcHBlcl90ZXN0MIIBIjAN
BgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEAv8rx2Q1hT5wyUP9TQg75o9p96LBk
r/fh5dQmoLr+SB0sJ/F4oXBojx5pujRRDFNXWY4FFWmd/ZyJGmnVCPu3T+kijmMo
I7SZyaQjQ0SnbztwMc99YDvQ1Jznbu7p5+KtcnSGDOk6P3MFs7IWBcaBhBsCcyCq
fd2kV9KjG89x5VDFZaPbYMH5ZlOEJtZ2JLSVS27BrFHFTzAdyfhyau3IhhbO9CR9
jujgCEj3UstPpFIb9rvMzfH0TATEcZ+ema1uulco9Que7icaFvVPKBMflNu/2B2P
wYZrZFYiBftrJx+v3GL+JgZYkn1nooQYFYRvyIAiOPM+5Xli79P8xZjrcwIDAQAB
o1MwUTAdBgNVHQ4EFgQUvl4L7fVG2b4TxPbhBDvCT7BT924wHwYDVR0jBBgwFoAU
vl4L7fVG2b4TxPbhBDvCT7BT924wDwYDVR0TAQH/BAUwAwEB/zANBgkqhkiG9w0B
AQsFAAOCAQEABWB1D1XgMdBabNxxmGq7Y2iBxsonHjuVlASc8InSJHr/jFHjHvS9
y2gtBkQ9P28lIJROkrzXiYM5idyxdijOvwQLKTcJcH95N/h+LPRGvy8a2j2c01LZ
xfDPBOI2KLymnwJS+kQJSm6l5BJBaZxtfnLlgzTaDY1WOOSWmpw0YFS6rbLDrpU3
2Ue8SVlHRBxIID/RgIFcuASSCW+1gvIYDIfvZ9AcS29QPl1oDBoPXAzL8rWOChov
VfX6aXy77rZ1efGfLaWZD1yADp+bg033FkqpOf4PtZpixzbZyDmbh6hrvTuX/y4w
VsNtFCX7LLH/W4mSvkvIws1tm8OtphLn3A==
-----END CERTIFICATE-----)";

constexpr auto kDeadlineMaxTime = std::chrono::seconds{60};

}  // namespace

// NOLINTNEXTLINE(readability-identifier-naming)
[[maybe_unused]] void TlsWriteAllBuffered(benchmark::State& state) {
    engine::RunStandalone(2, [&]() {
        const auto deadline = Deadline::FromDuration(kDeadlineMaxTime);

        TcpListener tcp_listener;
        auto [server, client] = tcp_listener.MakeSocketPair(deadline);

        crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
            crypto::LoadCertificatesChainFromString(cert),
            crypto::PrivateKey::LoadFromString(key)
        );
        auto server_task = engine::AsyncNoTracing(
            [deadline, &ssl_ctx](auto&& server) {
                auto tls_server =
                    io::TlsWrapper::StartTlsServer(std::forward<decltype(server)>(server), ssl_ctx, deadline);

                std::array<std::byte, 16'384> buf{};
                while (tls_server.RecvSome(buf.data(), buf.size(), deadline) > 0) {
                    /* receiving msgs */
                }
            },
            std::move(server)
        );

        const engine::io::IoData msg{"msg", 3};
        const std::string payload(state.range(0), 'x');
        const engine::io::IoData big_msg{payload.data(), payload.size()};

        {
            auto tls_client = io::TlsWrapper::StartTlsClient(std::move(client), {}, deadline);

            for ([[maybe_unused]] auto _ : state) {
                auto send_bytes =
                    tls_client.WriteAll({msg, msg, msg, big_msg, msg, msg, big_msg, msg, big_msg, msg, msg}, deadline);
                benchmark::DoNotOptimize(send_bytes);
            }
            [[maybe_unused]] auto raw_client = tls_client.StopTls(deadline);
        }

        server_task.Get();
    });
}

BENCHMARK(TlsWriteAllBuffered)->RangeMultiplier(2)->Range(1 << 6, 1 << 12)->Unit(benchmark::kNanosecond);

// NOLINTNEXTLINE(readability-identifier-naming)
[[maybe_unused]] void TlsWriteAllDefault(benchmark::State& state) {
    engine::RunStandalone(2, [&]() {
        const auto deadline = Deadline::FromDuration(kDeadlineMaxTime);

        TcpListener tcp_listener;
        auto [server, client] = tcp_listener.MakeSocketPair(deadline);

        crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
            crypto::LoadCertificatesChainFromString(cert),
            crypto::PrivateKey::LoadFromString(key)
        );
        auto server_task = engine::AsyncNoTracing(
            [deadline, &ssl_ctx](auto&& server) {
                auto tls_server =
                    io::TlsWrapper::StartTlsServer(std::forward<decltype(server)>(server), ssl_ctx, deadline);

                std::array<std::byte, 16'384> buf{};
                while (tls_server.RecvSome(buf.data(), buf.size(), deadline) > 0) {
                    /* receiving msgs */
                }
            },
            std::move(server)
        );

        const engine::io::IoData msg{"msg", 3};
        const std::string payload(state.range(0), 'x');
        const engine::io::IoData big_msg{payload.data(), payload.size()};

        {
            auto tls_client = io::TlsWrapper::StartTlsClient(std::move(client), {}, deadline);

            std::size_t send_bytes{0};
            for ([[maybe_unused]] auto _ : state) {
                for (const auto& io_data : {msg, msg, msg, big_msg, msg, msg, big_msg, msg, big_msg, msg, msg}) {
                    send_bytes += tls_client.WriteAll(io_data.data, io_data.len, deadline);
                }
                benchmark::DoNotOptimize(send_bytes);
            }
            [[maybe_unused]] auto raw_client = tls_client.StopTls(deadline);
        }

        server_task.Get();
    });
}

BENCHMARK(TlsWriteAllDefault)->RangeMultiplier(2)->Range(1 << 6, 1 << 12)->Unit(benchmark::kNanosecond);

// One client coroutine: RecvNoblock, then SendAll. The timer covers both calls.
// Two client coroutines: a reader stays blocked in RecvSome; the writer calls SendAll.
// The timer covers SendAll only.
//
// range(0) is the payload size in bytes.
// range(1) is the target send rate. 0 means send as fast as the socket allows.
// The pacing wait is outside the timer.
// p50_us / p90_us / p95_us / p99_us are that same latency. achieved_rps is the rate actually sustained.
enum class DuplexMode { kTryRecvInSender, kReaderBlocked };

int64_t ThreadCpuNs() {
    struct timespec ts {};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1'000'000'000LL + ts.tv_nsec;
}

int64_t Percentile(std::vector<int64_t> samples, double p) {
    if (samples.empty()) {
        return 0;
    }
    std::sort(samples.begin(), samples.end());
    const auto idx = static_cast<std::size_t>(p * static_cast<double>(samples.size() - 1));
    return samples[idx];
}

void RunDuplex(benchmark::State& state, DuplexMode mode) {
    engine::RunStandalone(4, [&]() {
        const auto deadline = Deadline::FromDuration(kDeadlineMaxTime);
        const auto payload_size = static_cast<std::size_t>(state.range(0));
        const auto target_rps = state.range(1);
        const auto period = target_rps > 0 ? std::chrono::nanoseconds(1'000'000'000 / target_rps)
                                            : std::chrono::nanoseconds::zero();

        TcpListener tcp_listener;
        auto [server, client] = tcp_listener.MakeSocketPair(deadline);

        crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
            crypto::LoadCertificatesChainFromString(cert),
            crypto::PrivateKey::LoadFromString(key)
        );
        auto server_task = engine::AsyncNoTracing(
            [deadline, &ssl_ctx](auto&& server) {
                auto tls_server =
                    io::TlsWrapper::StartTlsServer(std::forward<decltype(server)>(server), ssl_ctx, deadline);
                std::array<std::byte, 16 * 1024> buf{};
                while (!engine::current_task::ShouldCancel()) {
                    try {
                        if (tls_server.RecvSome(buf.data(), buf.size(), deadline) == 0) {
                            break;
                        }
                    } catch (...) {
                        if (engine::current_task::ShouldCancel()) {
                            break;
                        }
                        throw;
                    }
                }
            },
            std::move(server)
        );

        auto tls_client = io::TlsWrapper::StartTlsClient(std::move(client), {}, deadline);
        const std::string payload(payload_size, 'x');

        engine::TaskWithResult<void> reader;
        if (mode == DuplexMode::kReaderBlocked) {
            reader = engine::AsyncNoTracing([&tls_client, deadline] {
                std::array<std::byte, 256> buf{};
                while (!engine::current_task::ShouldCancel()) {
                    try {
                        if (tls_client.RecvSome(buf.data(), buf.size(), deadline) == 0) {
                            break;
                        }
                    } catch (...) {
                        if (engine::current_task::ShouldCancel()) {
                            break;
                        }
                        throw;
                    }
                }
            });
        }

        std::array<std::byte, 1> scratch{};
        std::vector<int64_t> samples;
        samples.reserve(static_cast<std::size_t>(state.max_iterations));
        int64_t cpu_ns = 0;
        int64_t over_period = 0;
        const auto wall0 = std::chrono::steady_clock::now();
        auto next = wall0;
        for ([[maybe_unused]] auto _ : state) {
            if (target_rps > 0) {
                const auto wait_from = std::chrono::steady_clock::now();
                if (wait_from + std::chrono::microseconds(200) < next) {
                    engine::SleepUntil(next - std::chrono::microseconds(100));
                }
                while (std::chrono::steady_clock::now() < next) {
                }
                next += period;
            }

            const auto cpu0 = ThreadCpuNs();
            const auto t0 = std::chrono::steady_clock::now();
            if (mode == DuplexMode::kTryRecvInSender) {
                benchmark::DoNotOptimize(tls_client.RecvNoblock(scratch.data(), scratch.size()));
            }
            const auto sent = tls_client.SendAll(payload.data(), payload.size(), deadline);
            const auto t1 = std::chrono::steady_clock::now();
            cpu_ns += ThreadCpuNs() - cpu0;
            benchmark::DoNotOptimize(sent);

            const auto lat_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count();
            samples.push_back(lat_ns);
            if (target_rps > 0 && lat_ns > period.count()) {
                ++over_period;
            }
            state.SetIterationTime(static_cast<double>(lat_ns) / 1e9);
        }
        const auto wall_ns =
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - wall0).count();

        state.SetItemsProcessed(state.iterations());
        state.SetBytesProcessed(state.iterations() * static_cast<std::int64_t>(payload.size()));
        const auto n = static_cast<double>(samples.size());
        state.counters["p50_us"] = static_cast<double>(Percentile(samples, 0.50)) / 1e3;
        state.counters["p90_us"] = static_cast<double>(Percentile(samples, 0.90)) / 1e3;
        state.counters["p95_us"] = static_cast<double>(Percentile(samples, 0.95)) / 1e3;
        state.counters["p99_us"] = static_cast<double>(Percentile(samples, 0.99)) / 1e3;
        state.counters["cpu_us"] = n > 0 ? static_cast<double>(cpu_ns) / 1e3 / n : 0;
        state.counters["achieved_rps"] = wall_ns > 0 ? n * 1e9 / static_cast<double>(wall_ns) : 0;
        state.counters["over_period_pct"] = n > 0 ? 100.0 * static_cast<double>(over_period) / n : 0;

        if (reader.IsValid()) {
            reader.RequestCancel();
            reader.Get();
        }
        {
            auto raw_client = tls_client.StopTls(deadline);
            raw_client.Close();
        }
        server_task.RequestCancel();
        try {
            server_task.Get();
        } catch (const engine::TaskCancelledException&) {
        }
    });
}

void TlsTryRecv(benchmark::State& state) { RunDuplex(state, DuplexMode::kTryRecvInSender); }

void TlsFullDuplex(benchmark::State& state) { RunDuplex(state, DuplexMode::kReaderBlocked); }

BENCHMARK(TlsTryRecv)
    ->ArgsProduct({
        {64, 1024, 16384, 65536},
        {0, 500, 2000, 10000},
    })
    ->Iterations(400)
    ->UseManualTime()
    ->Unit(benchmark::kMicrosecond);

BENCHMARK(TlsFullDuplex)
    ->ArgsProduct({
        {64, 1024, 16384, 65536},
        {0, 500, 2000, 10000},
    })
    ->Iterations(400)
    ->UseManualTime()
    ->Unit(benchmark::kMicrosecond);

// Socket pair is already open, then both
// sides run StartTls*. That includes BIO creation (socket BIO on release,
// BIO pair on the current wrapper) and the handshake.
void TlsSetup(benchmark::State& state) {
    engine::RunStandalone(2, [&]() {
        const auto deadline = Deadline::FromDuration(kDeadlineMaxTime);
        crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
            crypto::LoadCertificatesChainFromString(cert),
            crypto::PrivateKey::LoadFromString(key)
        );

        std::vector<int64_t> samples;
        samples.reserve(static_cast<std::size_t>(state.max_iterations));

        for ([[maybe_unused]] auto _ : state) {
            TcpListener tcp_listener;
            auto [server, client] = tcp_listener.MakeSocketPair(deadline);

            engine::SingleConsumerEvent go;
            engine::SingleConsumerEvent server_ready;
            engine::SingleConsumerEvent release_server;

            auto server_task = engine::AsyncNoTracing(
                [&ssl_ctx, &go, &server_ready, &release_server, deadline](auto&& accepted) {
                    if (!go.WaitForEvent()) {
                        return;
                    }
                    auto tls_server = io::TlsWrapper::StartTlsServer(
                        std::forward<decltype(accepted)>(accepted), ssl_ctx, deadline
                    );
                    server_ready.Send();
                    if (!release_server.WaitForEvent()) {
                        return;
                    }
                    auto raw = tls_server.StopTls(deadline);
                    raw.Close();
                },
                std::move(server)
            );

            const auto t0 = std::chrono::steady_clock::now();
            go.Send();
            auto tls_client = io::TlsWrapper::StartTlsClient(std::move(client), {}, deadline);
            const auto t1 = std::chrono::steady_clock::now();

            const auto lat_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count();
            samples.push_back(lat_ns);
            state.SetIterationTime(static_cast<double>(lat_ns) / 1e9);

            if (!server_ready.WaitForEvent()) {
                server_task.RequestCancel();
                server_task.Get();
                return;
            }
            release_server.Send();
            auto raw_client = tls_client.StopTls(deadline);
            raw_client.Close();
            server_task.Get();
        }

        const auto n = static_cast<double>(samples.size());
        state.counters["p50_us"] = n > 0 ? static_cast<double>(Percentile(samples, 0.50)) / 1e3 : 0;
        state.counters["p90_us"] = n > 0 ? static_cast<double>(Percentile(samples, 0.90)) / 1e3 : 0;
        state.counters["p95_us"] = n > 0 ? static_cast<double>(Percentile(samples, 0.95)) / 1e3 : 0;
        state.counters["p99_us"] = n > 0 ? static_cast<double>(Percentile(samples, 0.99)) / 1e3 : 0;
        state.SetItemsProcessed(state.iterations());
    });
}

BENCHMARK(TlsSetup)->Iterations(200)->UseManualTime()->Unit(benchmark::kMicrosecond);

int BenchBioWrite(BIO*, const char*, size_t, size_t* written) noexcept {
    *written = 0;
    return 0;
}

int BenchBioRead(BIO*, char*, size_t, size_t* read) noexcept {
    *read = 0;
    return 0;
}

// range 0: one BIO_new of a socket-style method (release SetUp, per connection).
// range 1: BIO_new_bio_pair with the same 17 KiB buffers as TlsWrapper.
void BioCreate(benchmark::State& state) {
    const bool pair = state.range(0) == 1;
    const BIO_METHOD* method = nullptr;
    if (!pair) {
        static BIO_METHOD* storage = nullptr;
        if (storage == nullptr) {
            storage = BIO_meth_new(BIO_get_new_index(), "bench-socket");
            BIO_meth_set_write_ex(storage, &BenchBioWrite);
            BIO_meth_set_read_ex(storage, &BenchBioRead);
        }
        method = storage;
    }

    for ([[maybe_unused]] auto _ : state) {
        if (pair) {
            BIO* internal = nullptr;
            BIO* external = nullptr;
            if (1 != BIO_new_bio_pair(&internal, 17 * 1024, &external, 17 * 1024)) {
                state.SkipWithError("BIO_new_bio_pair failed");
                return;
            }
            BIO_free(internal);
            BIO_free(external);
        } else {
            BIO* bio = BIO_new(method);
            if (bio == nullptr) {
                state.SkipWithError("BIO_new failed");
                return;
            }
            BIO_free(bio);
        }
    }
}

BENCHMARK(BioCreate)->Arg(0)->Arg(1)->Unit(benchmark::kNanosecond);

USERVER_NAMESPACE_END
