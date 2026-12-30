#include <algorithm>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

#include <userver/engine/deadline.hpp>
#include <userver/engine/io/fd_poller.hpp>
#include <userver/engine/single_consumer_event.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/engine/task/cancel.hpp>
#include <userver/engine/task/current_task.hpp>
#include <userver/engine/wait_any.hpp>
#include <userver/utest/http_server_mock.hpp>
#include <userver/utest/simple_server.hpp>
#include <userver/utest/utest.hpp>
#include <userver/utils/scope_guard.hpp>

#include "wrappers.hpp"

USERVER_NAMESPACE_BEGIN

namespace {

namespace native = curl::native;
using Poller = engine::io::FdPoller;
using EasyHandle = std::unique_ptr<native::CURL, decltype(&native::curl_easy_cleanup)>;

void CheckCurl(native::CURLcode code) {
    if (code != native::CURLE_OK) {
        throw std::runtime_error(native::curl_easy_strerror(code));
    }
}

void CheckCurl(native::CURLMcode code) {
    if (code != native::CURLM_OK) {
        throw std::runtime_error(native::curl_multi_strerror(code));
    }
}

EasyHandle MakeRequest(const std::string& url) {
    curl::impl::CurlGlobal::Init();
    EasyHandle easy{native::curl_easy_init(), &native::curl_easy_cleanup};
    if (!easy) {
        throw std::runtime_error("curl_easy_init failed");
    }
    CheckCurl(native::curl_easy_setopt(easy.get(), native::CURLOPT_URL, url.c_str()));
    CheckCurl(native::curl_easy_setopt(easy.get(), native::CURLOPT_NOPROXY, "*"));
    CheckCurl(native::curl_easy_setopt(easy.get(), native::CURLOPT_NOSIGNAL, 1L));
    return easy;
}

// A single coroutine owns CURLM and all of its pollers.
class CurlMultiDriver final {
public:
    CurlMultiDriver() {
        if (!multi_) {
            throw std::runtime_error("curl_multi_init failed");
        }
        CheckCurl(native::curl_multi_setopt(multi_.get(), native::CURLMOPT_SOCKETDATA, this));
        CheckCurl(native::curl_multi_setopt(multi_.get(), native::CURLMOPT_SOCKETFUNCTION, &OnSocket));
        CheckCurl(native::curl_multi_setopt(multi_.get(), native::CURLMOPT_TIMERDATA, this));
        CheckCurl(native::curl_multi_setopt(multi_.get(), native::CURLMOPT_TIMERFUNCTION, &OnTimer));
    }

    ~CurlMultiDriver() {
        stopping_ = true;
        for (const auto& item : pollers_) {
            if (item.second->IsValid()) {
                item.second->Invalidate();
            }
        }
        pollers_.clear();
        for (const auto& item : requests_) {
            native::curl_multi_remove_handle(multi_.get(), item.first);
        }
    }

    native::CURL* Add(EasyHandle request) {
        auto* handle = request.get();
        const auto entry = requests_.emplace(handle, std::move(request)).first;
        const auto result = native::curl_multi_add_handle(multi_.get(), handle);
        if (result != native::CURLM_OK) {
            requests_.erase(entry);
            CheckCurl(result);
        }
        return handle;
    }

    void Remove(native::CURL* handle) {
        CheckCurl(native::curl_multi_remove_handle(multi_.get(), handle));
        requests_.erase(handle);
    }

    native::CURLMsg WaitForCompletion() {
        const auto test_deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
        while (!test_deadline.IsReached()) {
            int messages_left = 0;
            if (const auto* message = native::curl_multi_info_read(multi_.get(), &messages_left)) {
                return *message;
            }

            Advance(test_deadline);
        }
        throw std::runtime_error("libcurl transfer did not complete before the test deadline");
    }

    void DriveUntilSignaled(engine::SingleConsumerEvent& signal) {
        const auto test_deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
        while (!test_deadline.IsReached()) {
            if (Advance(test_deadline, &signal)) {
                return;
            }
        }
        throw std::runtime_error("Server did not signal before the test deadline");
    }

private:
    struct Event {
        native::curl_socket_t fd{CURL_SOCKET_TIMEOUT};
        int flags{0};
        bool signaled{false};
    };

    bool Advance(engine::Deadline deadline, engine::SingleConsumerEvent* signal = nullptr) {
        const auto event = WaitForEvent(std::min(deadline, timer_), signal);
        engine::current_task::CancellationPoint();
        if (event.signaled) {
            return true;
        }
        if (event.fd != CURL_SOCKET_TIMEOUT || timer_.IsReached()) {
            int running = 0;
            CheckCurl(native::curl_multi_socket_action(multi_.get(), event.fd, event.flags, &running));
        }
        return false;
    }

    Event WaitForEvent(engine::Deadline deadline, engine::SingleConsumerEvent* signal) {
        if (deadline.IsReached()) {
            return {};
        }
        if (pollers_.empty() && !signal) {
            engine::InterruptibleSleepUntil(deadline);
            return {};
        }

        constexpr std::uint64_t kSignalId = 0;
        auto wait = engine::MakeWaitAny();
        if (signal) {
            wait.Append(kSignalId, *signal);
        }
        for (const auto& [fd, poller] : pollers_) {
            // WaitAny removes the selected awaitable. Rebuild the set for the next action.
            wait.Append(static_cast<std::uint64_t>(fd) + 1, *poller);
        }
        const auto ready = wait.WaitUntil(deadline);
        if (!ready) {
            return {};
        }
        if (*ready == kSignalId) {
            return {.signaled = true};
        }
        const auto fd = static_cast<native::curl_socket_t>(*ready - 1);
        const auto kind = pollers_.at(fd)->GetReady().value();
        switch (kind) {
            case Poller::Kind::kRead:
                return {fd, CURL_CSELECT_IN};
            case Poller::Kind::kWrite:
                return {fd, CURL_CSELECT_OUT};
            case Poller::Kind::kReadWrite:
                return {fd, CURL_CSELECT_IN | CURL_CSELECT_OUT};
        }
        throw std::runtime_error("Unexpected FdPoller event");
    }

    static int OnSocket(native::CURL*, native::curl_socket_t fd, int events, void* data, void*) noexcept {
        auto& self = *static_cast<CurlMultiDriver*>(data);
        try {
            if (const auto old = self.pollers_.find(fd); old != self.pollers_.end()) {
                old->second->Invalidate();
                self.pollers_.erase(old);
            }
            if (events == CURL_POLL_REMOVE || events == CURL_POLL_NONE || self.stopping_) {
                return 0;
            }
            const auto kind = events == CURL_POLL_IN     ? Poller::Kind::kRead
                              : events == CURL_POLL_OUT  ? Poller::Kind::kWrite
                                                         : Poller::Kind::kReadWrite;
            auto poller = std::make_unique<Poller>(engine::current_task::GetEventThread());
            auto inserted = self.pollers_.emplace(fd, std::move(poller)).first;
            try {
                inserted->second->Reset(fd, kind);
            } catch (...) {
                self.pollers_.erase(inserted);
                throw;
            }
            return 0;
        } catch (...) {
            return -1;
        }
    }

    static int OnTimer(native::CURLM*, long timeout_ms, void* data) noexcept {
        auto& self = *static_cast<CurlMultiDriver*>(data);
        self.timer_ =
            timeout_ms < 0 ? engine::Deadline{} : engine::Deadline::FromDuration(std::chrono::milliseconds{timeout_ms});
        return 0;
    }

    bool stopping_{false};
    engine::Deadline timer_;
    std::map<native::curl_socket_t, std::unique_ptr<Poller>> pollers_;
    std::map<native::CURL*, EasyHandle> requests_;
    std::unique_ptr<native::CURLM, decltype(&native::curl_multi_cleanup)> multi_{
        native::curl_multi_init(), &native::curl_multi_cleanup
    };
};

UTEST(CurlMultiFdPoller, CompletesWhileAnotherResponseIsPending) {
    const utest::SimpleServer stalled_server{[](const auto&) -> utest::SimpleServer::Response {
        return {{}, utest::SimpleServer::Response::kTryReadMore};
    }};
    const utest::HttpServerMock fast_server{[](const auto&) -> utest::HttpServerMock::HttpResponse {
        return {204, {}, {}};
    }};
    auto stalled_request = MakeRequest(stalled_server.GetBaseUrl());
    auto fast_request = MakeRequest(fast_server.GetBaseUrl());
    CurlMultiDriver driver;
    auto* stalled = driver.Add(std::move(stalled_request));
    auto* fast = driver.Add(std::move(fast_request));

    const auto completion = driver.WaitForCompletion();

    ASSERT_EQ(completion.msg, native::CURLMSG_DONE);
    ASSERT_EQ(completion.easy_handle, fast);
    ASSERT_EQ(completion.data.result, native::CURLE_OK);
    long status = 0;
    CheckCurl(native::curl_easy_getinfo(fast, native::CURLINFO_RESPONSE_CODE, &status));
    EXPECT_EQ(status, 204);
    driver.Remove(stalled);
}

UTEST(CurlMultiFdPoller, ReportsTransferTimeoutWithNoResponse) {
    const utest::SimpleServer server{[](const auto&) -> utest::SimpleServer::Response {
        return {{}, utest::SimpleServer::Response::kTryReadMore};
    }};
    auto request = MakeRequest(server.GetBaseUrl());
    CheckCurl(native::curl_easy_setopt(request.get(), native::CURLOPT_TIMEOUT_MS, 100L));
    CurlMultiDriver driver;
    auto* handle = driver.Add(std::move(request));

    const auto completion = driver.WaitForCompletion();

    ASSERT_EQ(completion.msg, native::CURLMSG_DONE);
    ASSERT_EQ(completion.easy_handle, handle);
    EXPECT_EQ(completion.data.result, native::CURLE_OPERATION_TIMEDOUT);
}

UTEST(CurlMultiFdPoller, CancellingActiveTransferAllowsOtherTransferToComplete) {
    engine::SingleConsumerEvent stalled_request_received{engine::SingleConsumerEvent::NoAutoReset{}};
    engine::SingleConsumerEvent release_response;
    const utest::SimpleServer stalled_server{[&](const auto&) -> utest::SimpleServer::Response {
        stalled_request_received.Send();
        return {{}, utest::SimpleServer::Response::kTryReadMore};
    }};
    const utest::HttpServerMock other_server{[&](const auto&) -> utest::HttpServerMock::HttpResponse {
        if (!release_response.WaitForEventFor(utest::kMaxTestWaitTime)) {
            return {503, {}, {}};
        }
        return {204, {}, {}};
    }};
    auto stalled_request = MakeRequest(stalled_server.GetBaseUrl());
    auto other_request = MakeRequest(other_server.GetBaseUrl());
    CurlMultiDriver driver;
    auto* stalled = driver.Add(std::move(stalled_request));
    auto* other = driver.Add(std::move(other_request));

    {
        const utils::ScopeGuard release_on_exit{[&] { release_response.Send(); }};
        driver.DriveUntilSignaled(stalled_request_received);
        driver.Remove(stalled);
    }
    const auto completion = driver.WaitForCompletion();

    ASSERT_EQ(completion.msg, native::CURLMSG_DONE);
    ASSERT_EQ(completion.easy_handle, other);
    ASSERT_EQ(completion.data.result, native::CURLE_OK);
    long status = 0;
    CheckCurl(native::curl_easy_getinfo(other, native::CURLINFO_RESPONSE_CODE, &status));
    EXPECT_EQ(status, 204);
}

}  // namespace

USERVER_NAMESPACE_END
