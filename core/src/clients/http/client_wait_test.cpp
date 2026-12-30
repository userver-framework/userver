#include <userver/clients/http/client.hpp>
#include <userver/clients/http/client_core.hpp>

#include <chrono>

#include <userver/engine/sleep.hpp>
#include <userver/engine/task/current_task.hpp>
#include <userver/engine/task/task_with_result.hpp>
#include <userver/engine/wait_any.hpp>
#include <userver/logging/log.hpp>
#include <userver/utils/async.hpp>
#include <userver/utils/impl/internal_tag.hpp>

#include <userver/http/http_version.hpp>
#include <userver/utest/http_client.hpp>
#include <userver/utest/simple_server.hpp>
#include <userver/utest/utest.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

constexpr char kTestData[] = "Some test Data";
constexpr unsigned kRepetitions = 200;

using HttpResponse = utest::SimpleServer::Response;
using HttpRequest = utest::SimpleServer::Request;
using HttpCallback = utest::SimpleServer::OnRequest;

std::optional<HttpResponse> Process100(const HttpRequest& request) {
    const bool requires_continue = (request.find("Expect: 100-continue") != std::string::npos);

    if (requires_continue || request.empty()) {
        return HttpResponse{
            "HTTP/1.1 100 Continue\r\nContent-Length: "
            "0\r\n\r\n",
            HttpResponse::kWriteAndContinue
        };
    }

    return std::nullopt;
}

HttpResponse EchoSimpleCallback(const HttpRequest& request) {
    LOG_INFO() << "HTTP Server receive: " << request;

    const auto cont = Process100(request);
    if (cont) {
        return *cont;
    }

    const auto data_pos = request.find("\r\n\r\n");
    std::string payload;
    if (data_pos == std::string::npos) {
        // We have no headers after 100 Continue
        payload = request;
    } else {
        payload = request.substr(data_pos + 4);
    }
    LOG_INFO() << "HTTP Server sending payload: " << payload;

    return {
        "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Type: "
        "text/html\r\nContent-Length: " +
            std::to_string(payload.size()) + "\r\n\r\n" + payload,
        HttpResponse::kWriteAndClose
    };
}

HttpResponse SleepCallbackBase(const HttpRequest& request, std::chrono::milliseconds sleep_for) {
    LOG_INFO() << "HTTP Server receive: " << request;

    engine::InterruptibleSleepFor(sleep_for);

    return {
        "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: "
        "4096\r\n\r\n" +
            std::string(4096, '@'),
        HttpResponse::kWriteAndClose
    };
}

HttpResponse SleepCallback(const HttpRequest& request) { return SleepCallbackBase(request, utest::kMaxTestWaitTime); }

/// [HTTP Client - waitany]
std::size_t ProcessReadyRequests(std::vector<clients::http::ResponseFuture>& requests, engine::Deadline deadline) {
    std::size_t processed_requests = 0;

    while (auto indx = engine::WaitAnyUntil(deadline, requests)) {
        ++processed_requests;

        const std::shared_ptr<clients::http::Response> response = requests[*indx].Get();
        EXPECT_TRUE(response->IsOk());
    }

    return processed_requests;
}
/// [HTTP Client - waitany]

}  // namespace

UTEST(HttpClient, PerformsRequestOnSharedEventLoop) {
    const utest::SimpleServer server{&EchoSimpleCallback};
    clients::http::ClientSettings settings;
    settings.io_threads = 1;
    settings.use_shared_event_loop = true;
    clients::http::ClientCore client{
        utils::impl::InternalTag{}, settings, engine::current_task::GetTaskProcessor()
    };

    const auto response = client.CreateRequest().post(server.GetBaseUrl(), kTestData).perform();

    ASSERT_TRUE(response->IsOk());
    EXPECT_EQ(response->body_view(), kTestData);
}

UTEST(HttpClient, WaitAnySingle) {
    auto http_client_ptr = utest::CreateHttpClient();
    const utest::SimpleServer http_echo_server{&EchoSimpleCallback};

    for (unsigned i = 0; i < kRepetitions; ++i) {
        auto echo_future =
            http_client_ptr->CreateRequest()
                .post(http_echo_server.GetBaseUrl(), kTestData)
                .retry(1)
                .verify(true)
                .http_version(USERVER_NAMESPACE::http::HttpVersion::k11)
                .timeout(utest::kMaxTestWaitTime)
                .async_perform();

        auto resp = engine::WaitAny(echo_future);
        ASSERT_TRUE(resp);
        EXPECT_EQ(*resp, 0);
        auto response = echo_future.Get();
        EXPECT_TRUE(response->IsOk());
        EXPECT_EQ(response->body_view(), kTestData);
    }
}

UTEST(HttpClient, WaitAny) {
    auto http_client_ptr = utest::CreateHttpClient();
    const utest::SimpleServer http_sleep_server{&SleepCallback};
    const utest::SimpleServer http_echo_server{&EchoSimpleCallback};

    for (unsigned i = 0; i < kRepetitions; ++i) {
        auto timeout_future =
            http_client_ptr->CreateRequest()
                .post(http_sleep_server.GetBaseUrl(), kTestData)
                .retry(1)
                .verify(true)
                .http_version(USERVER_NAMESPACE::http::HttpVersion::k11)
                .timeout(utest::kMaxTestWaitTime)
                .async_perform();

        auto echo_future =
            http_client_ptr->CreateRequest()
                .post(http_echo_server.GetBaseUrl(), kTestData)
                .retry(1)
                .verify(true)
                .http_version(USERVER_NAMESPACE::http::HttpVersion::k11)
                .timeout(utest::kMaxTestWaitTime)
                .async_perform();

        auto resp = engine::WaitAny(timeout_future, echo_future);
        ASSERT_TRUE(resp);
        EXPECT_EQ(*resp, 1);
        auto response = echo_future.Get();
        EXPECT_TRUE(response->IsOk());
        EXPECT_EQ(response->body_view(), kTestData);
    }
}

UTEST(HttpClient, WaitAnyMany) {
    auto http_client_ptr = utest::CreateHttpClient();
    const utest::SimpleServer http_echo_server{&EchoSimpleCallback};

    std::vector<clients::http::ResponseFuture> async_requests;
    async_requests.reserve(kRepetitions);

    for (unsigned i = 0; i < kRepetitions; ++i) {
        async_requests.push_back(
            http_client_ptr->CreateRequest()
                .post(http_echo_server.GetBaseUrl(), kTestData)
                .retry(1)
                .verify(true)
                .http_version(USERVER_NAMESPACE::http::HttpVersion::k11)
                .timeout(utest::kMaxTestWaitTime)
                .async_perform()
        );
    }

    const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);

    const std::size_t processed = ProcessReadyRequests(async_requests, deadline);
    EXPECT_EQ(processed, async_requests.size());
    EXPECT_EQ(processed, kRepetitions);
}

UTEST(HttpClient, WaitAnyRetainsTokenAcrossCancelBeforeSubscription) {
    const auto client = utest::CreateHttpClient();
    const utest::SimpleServer server{&EchoSimpleCallback};
    auto future = client->CreateRequest().get(server.GetBaseUrl()).retry(1).async_perform();
    const auto token = future.GetAwaitableToken();
    ASSERT_FALSE(token.IsEmpty());
    engine::WaitAnyContext wait_any;
    wait_any.Append(17, future);
    future.Cancel();

    EXPECT_EQ(future.GetAwaitableToken(), token);
    const auto ready = wait_any.WaitFor(utest::kMaxTestWaitTime);
    ASSERT_TRUE(ready.has_value());
    EXPECT_EQ(ready.value(), 17);
    EXPECT_EQ(wait_any.GetSize(), 0);
}

UTEST(HttpClient, WaitAnyRetainsTokenAcrossCancelAfterSubscription) {
    const auto client = utest::CreateHttpClient();
    const utest::SimpleServer server{&SleepCallback};
    auto future =
        client->CreateRequest().get(server.GetBaseUrl()).retry(1).timeout(utest::kMaxTestWaitTime).async_perform();
    const auto token = future.GetAwaitableToken();
    engine::WaitAnyContext wait_any;
    wait_any.Append(future);
    const auto initial = wait_any.WaitFor(std::chrono::milliseconds{20});
    ASSERT_FALSE(initial.has_value());
    ASSERT_EQ(initial.error(), engine::WaitAnyError::kTimeout);

    future.Cancel();
    EXPECT_EQ(future.GetAwaitableToken(), token);
    const auto ready = wait_any.WaitFor(utest::kMaxTestWaitTime);
    ASSERT_TRUE(ready.has_value());
    EXPECT_EQ(ready.value(), 0);
    EXPECT_EQ(wait_any.GetSize(), 0);
}

UTEST(HttpClient, WaitAnyRetainsTokenAcrossDetach) {
    const auto client = utest::CreateHttpClient();
    const utest::SimpleServer server{&EchoSimpleCallback};
    auto future = client->CreateRequest().get(server.GetBaseUrl()).retry(1).async_perform();
    const auto token = future.GetAwaitableToken();
    ASSERT_FALSE(token.IsEmpty());
    engine::WaitAnyContext wait_any;
    wait_any.Append(future);
    future.Detach();

    EXPECT_EQ(future.GetAwaitableToken(), token);
    const auto ready = wait_any.WaitFor(utest::kMaxTestWaitTime);
    ASSERT_TRUE(ready.has_value());
    EXPECT_EQ(ready.value(), 0);
}

// Catches heap-use-after-free when handle_completion runs before
// curl_multi_remove_handle: Get() destroys RequestState / resets the easy on a
// worker while the curl thread is still inside remove_handle (pollset).
UTEST(HttpClient, EasyResetDoesNotRaceWithMultiRemove) {
    auto http_client_ptr = utest::CreateHttpClient();
    const utest::SimpleServer http_echo_server{&EchoSimpleCallback};

    constexpr unsigned kParallel = 8;
    constexpr unsigned kPerTask = 100;

    std::vector<engine::TaskWithResult<void>> tasks;
    tasks.reserve(kParallel);
    for (unsigned t = 0; t < kParallel; ++t) {
        tasks.push_back(utils::Async("http-easy-reset-race", [&] {
            for (unsigned i = 0; i < kPerTask; ++i) {
                auto response =
                    http_client_ptr->CreateRequest()
                        .post(http_echo_server.GetBaseUrl(), kTestData)
                        .retry(1)
                        .timeout(utest::kMaxTestWaitTime)
                        .perform();
                EXPECT_TRUE(response->IsOk());
                EXPECT_EQ(response->body_view(), kTestData);
            }
        }));
    }
    for (auto& task : tasks) {
        task.Get();
    }
}

USERVER_NAMESPACE_END
