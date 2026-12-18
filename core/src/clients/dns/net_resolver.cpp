#include <clients/dns/net_resolver.hpp>

#include <netinet/in.h>
#include <sys/select.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <exception>
#include <fstream>
#include <limits>
#include <memory>
#include <unordered_map>

#include <ares.h>
#include <fmt/format.h>
#include <fmt/ranges.h>
#include <moodycamel/concurrentqueue.h>

#include <clients/dns/helpers.hpp>
#include <clients/dns/wrappers.hpp>
#include <userver/clients/dns/common.hpp>
#include <userver/clients/dns/exception.hpp>
#include <userver/engine/async.hpp>
#include <userver/engine/io/poller.hpp>
#include <userver/engine/task/cancel.hpp>
#include <userver/engine/task/task.hpp>
#include <userver/formats/json.hpp>
#include <userver/logging/log.hpp>
#include <userver/rcu/rcu.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/async.hpp>
#include <userver/utils/mock_now.hpp>
#include <userver/utils/periodic_task.hpp>
#include <userver/utils/str_icase.hpp>
#include <userver/utils/text_light.hpp>

USERVER_NAMESPACE_BEGIN

namespace clients::dns {
namespace {

// Sockets poll timeout to avoid ares internal pipeline stalling
constexpr auto kMaxAresProcessDelay = std::chrono::milliseconds{100};

std::exception_ptr MakeNotResolvedException(std::string_view name, std::string_view reason) {
    return std::make_exception_ptr(NotResolvedException{fmt::format("Could not resolve {}: {}", name, reason)});
}

#if ARES_VERSION >= 0x011c00
std::string CanonicalDnsName(std::string name) {
    if (!name.empty() && name.back() == '.') {
        name.pop_back();
    }
    if (!utils::text::IsAscii(name)) {
        throw NotResolvedException{"Non-ASCII SVCB address owner"};
    }
    utils::text::AsciiToLower(name);
    return name;
}

void ReadSvcbAdditional(const ares_dns_record_t& response, SvcbResponse& result) {
    for (const auto& record : result.records) {
        if (record.priority && record.target != ".") {
            result.additional.try_emplace(CanonicalDnsName(record.target));
        }
    }
    const auto count = ::ares_dns_record_rr_cnt(&response, ARES_SECTION_ADDITIONAL);
    for (std::size_t i = 0; i < count; ++i) {
        const auto* rr = ::ares_dns_record_rr_get_const(&response, ARES_SECTION_ADDITIONAL, i);
        const auto it = result.additional.find(CanonicalDnsName(::ares_dns_rr_get_name(rr)));
        if (it == result.additional.end() || ::ares_dns_rr_get_class(rr) != ARES_CLASS_IN) {
            continue;
        }
        engine::io::Sockaddr addr;
        if (::ares_dns_rr_get_type(rr) == ARES_REC_TYPE_A) {
            auto* sa = addr.As<sockaddr_in>();
            sa->sin_family = AF_INET;
            sa->sin_addr = *::ares_dns_rr_get_addr(rr, ARES_RR_A_ADDR);
        } else if (::ares_dns_rr_get_type(rr) == ARES_REC_TYPE_AAAA) {
            auto* sa = addr.As<sockaddr_in6>();
            sa->sin6_family = AF_INET6;
            const auto* raw = ::ares_dns_rr_get_addr6(rr, ARES_RR_AAAA_ADDR);
            static_assert(sizeof(sa->sin6_addr) == sizeof(*raw));
            std::memcpy(&sa->sin6_addr, raw, sizeof(*raw));
        } else {
            continue;
        }
        auto& addresses = it->second;
        const auto ttl = std::chrono::seconds{::ares_dns_rr_get_ttl(rr)};
        addresses.ttl = addresses.addrs.empty() ? ttl : std::min(addresses.ttl, ttl);
        addresses.addrs.push_back(addr);
    }
    for (auto it = result.additional.begin(); it != result.additional.end();) {
        if (it->second.addrs.empty()) {
            it = result.additional.erase(it);
        } else {
            impl::SortAddrs(it->second.addrs);
            ++it;
        }
    }
}

SvcbResponse ReadSvcbResponse(const ares_dns_record_t& response, std::string_view owner) {
    SvcbResponse result;
    result.ttl = std::chrono::seconds::max();
    if (!owner.empty() && owner.back() == '.') {
        owner.remove_suffix(1);
    }
    const auto count = ::ares_dns_record_rr_cnt(&response, ARES_SECTION_ANSWER);
    for (std::size_t i = 0; i < count; ++i) {
        const auto* rr = ::ares_dns_record_rr_get_const(&response, ARES_SECTION_ANSWER, i);
        if (::ares_dns_rr_get_type(rr) != ARES_REC_TYPE_SVCB || ::ares_dns_rr_get_class(rr) != ARES_CLASS_IN) {
            continue;
        }
        std::string_view name{::ares_dns_rr_get_name(rr)};
        if (!name.empty() && name.back() == '.') {
            name.remove_suffix(1);
        }
        if (!utils::StrIcaseEqual{}(name, owner)) {
            continue;
        }

        SvcbRecord record;
        record.priority = ::ares_dns_rr_get_u16(rr, ARES_RR_SVCB_PRIORITY);
        record.target = ::ares_dns_rr_get_str(rr, ARES_RR_SVCB_TARGET);
        if (record.target.empty()) {
            record.target = ".";
        }
        const auto param_count = ::ares_dns_rr_get_opt_cnt(rr, ARES_RR_SVCB_PARAMS);
        for (std::size_t j = 0; j < param_count; ++j) {
            const unsigned char* value = nullptr;
            std::size_t size = 0;
            const auto key = ::ares_dns_rr_get_opt(rr, ARES_RR_SVCB_PARAMS, j, &value, &size);
            if (!record.params.empty() && key <= record.params.rbegin()->first) {
                throw NotResolvedException{"SVCB parameters are not strictly increasing"};
            }
            record.params.emplace(key, size ? std::string{reinterpret_cast<const char*>(value), size} : std::string{});
        }
        result.ttl = std::min(result.ttl, std::chrono::seconds{::ares_dns_rr_get_ttl(rr)});
        result.records.push_back(std::move(record));
    }
    if (result.records.empty()) {
        throw NotResolvedException{"Empty SVCB RRset"};
    }
    ReadSvcbAdditional(response, result);
    return result;
}
#endif

}  // namespace

class NetResolver::Impl {
public:
    struct Request {
        Request(Impl& owner, std::string&& name)
            : owner{owner},
              name{std::move(name)}
        {}

        Impl& owner;

        // request info
        std::string name;
        engine::Promise<Response> promise;

        // response data
        std::chrono::system_clock::time_point processed_at;
        int status{ARES_ENOTINITIALIZED};
        impl::AddrinfoPtr addrinfo;
    };

    struct SvcbRequest {
        std::string name;
        engine::Promise<SvcbResponse> promise;
    };

    Impl(
        engine::TaskProcessor& fs_task_processor,
        std::chrono::milliseconds query_timeout,
        int query_attempts,
        std::string servers_csv
    )
        : fs_task_processor(fs_task_processor),
          query_timeout(query_timeout),
          query_attempts(query_attempts),
          servers_csv(std::move(servers_csv))
    {
        // Might've been better to replace asocket as well but that requires
        // reimplementing a lot of configuration steps.
        socket_functions.aclose = &SocketCloseCallback;
    }

    engine::TaskProcessor& fs_task_processor;
    const std::chrono::milliseconds query_timeout;
    const int query_attempts;
    const std::string servers_csv;

    struct ::ares_socket_functions socket_functions {};
    std::vector<ares_socket_t> sockets_to_close;
    engine::io::Poller poller;
    impl::ChannelPtr channel;
    moodycamel::ConcurrentQueue<std::unique_ptr<Request>> requests_queue;
    std::vector<std::unique_ptr<Request>> responses_queue;
    moodycamel::ConcurrentQueue<std::unique_ptr<SvcbRequest>> svcb_requests_queue;
    engine::Task worker_task;

#if ARES_VERSION >= 0x011c00
    static void SvcbCallback(void* arg, ares_status_t status, std::size_t, const ares_dns_record_t* response) noexcept {
        std::unique_ptr<SvcbRequest> request{static_cast<SvcbRequest*>(arg)};
        try {
            if (status != ARES_SUCCESS) {
                request->promise.set_exception(MakeNotResolvedException(request->name, ::ares_strerror(status)));
            } else {
                request->promise.set_value(ReadSvcbResponse(*response, request->name));
            }
        } catch (...) {
            request->promise.set_exception(std::current_exception());
        }
    }

    void ProcessSvcbRequests() {
        std::unique_ptr<SvcbRequest> request;
        while (svcb_requests_queue.try_dequeue(request)) {
            // A cached response may invoke the callback and destroy the request
            // before ares_query_dnsrec returns.
            const auto name = request->name;
            auto channel_scope = channel.Use();
            // The callback owns the request even when it runs synchronously.
            ::ares_query_dnsrec(
                channel_scope->get(),
                name.c_str(),
                ARES_CLASS_IN,
                ARES_REC_TYPE_SVCB,
                &SvcbCallback,
                request.release(),
                nullptr
            );
        }
    }
#endif

#if ARES_VERSION >= 0x011400
    static void SockStateCallback(void*, ares_socket_t, int, int) {
        UASSERT_MSG(false, "This function must not be used");
    }

    static int SocketCloseCallback(ares_socket_t socket_fd, void* data) noexcept {
        auto* self = static_cast<Impl*>(data);
        UASSERT(self);
        // cannot operate on poller from here, deferring
        self->sockets_to_close.push_back(socket_fd);
        return 0;
    }
#else
    // Old versions required replacing all socket functions which we don't want.
    // But they weren't thread-aware so we can use old implementation.
    static void SockStateCallback(void* data, ares_socket_t socket_fd, int readable, int writable) noexcept {
        auto* self = static_cast<Impl*>(data);
        UASSERT(self);
        if (!readable && !writable) {
            // Socket is closing, ensure no watchers are running
            self->poller.Remove(socket_fd);
        }
    }

    static int SocketCloseCallback(ares_socket_t, void*) {
        UASSERT_MSG(false, "This function must not be used");
        return -1;
    }
#endif

    static void AddrinfoCallback(void* arg, int status, int /* timeouts */, struct ares_addrinfo* result) noexcept {
        std::unique_ptr<Request> request{static_cast<Request*>(arg)};
        UASSERT(request);
        request->processed_at = utils::datetime::MockNow();
        request->status = status;
        if (status == ARES_SUCCESS) {
            UASSERT(result);
            request->addrinfo.reset(result);
        }
        auto& queue = request->owner.responses_queue;
        queue.push_back(std::move(request));
    }

    void AddSocketEventsToPoller() {
        std::array<ares_socket_t, ARES_GETSOCK_MAXNUM> ares_sockets{};
        int mask = 0;
        {
            auto channel_scope = channel.Use();
            mask = ::ares_getsock(channel_scope->get(), ares_sockets.data(), ares_sockets.size());
        }
        for (size_t i = 0; i < ares_sockets.size(); ++i) {
            utils::Flags<engine::io::Poller::Event::Type> events;
            if (ARES_GETSOCK_READABLE(mask, i)) {
                events |= engine::io::Poller::Event::kRead;
            }
            if (ARES_GETSOCK_WRITABLE(mask, i)) {
                events |= engine::io::Poller::Event::kWrite;
            }
            if (events) {
                poller.Add(ares_sockets[i], events);
            }
        }
    }

    void PollEvents() {
        engine::io::Poller::Event poller_event;
        auto poll_status = poller.NextEvent(poller_event, engine::Deadline::FromDuration(kMaxAresProcessDelay));
        while (poll_status != engine::io::Poller::Status::kNoEvents) {
            if (poll_status == engine::io::Poller::Status::kInterrupt) {
                LOG_TRACE() << "Got an interrupt";
            } else if (poller_event.fd == engine::io::kInvalidFd) {
                LOG_LIMITED_WARNING() << "Got an event for the invalid fd";
            } else {
                ::ares_socket_t read_fd = ARES_SOCKET_BAD;
                ::ares_socket_t write_fd = ARES_SOCKET_BAD;

                LOG_TRACE() << "Got an event for fd " << poller_event.fd;
                if (poller_event.type & engine::io::Poller::Event::kRead) {
                    read_fd = poller_event.fd;
                }
                if (poller_event.type & engine::io::Poller::Event::kWrite) {
                    write_fd = poller_event.fd;
                }
                if (poller_event.type & engine::io::Poller::Event::kError) {
                    write_fd = poller_event.fd;
                    read_fd = poller_event.fd;
                }

                auto channel_scope = channel.Use();
                ::ares_process_fd(channel_scope->get(), read_fd, write_fd);
            }
            poll_status = poller.NextEventNoblock(poller_event);
        }
    }

    void ProcessResponses() {
        for (auto& request : responses_queue) {
            if (request->status != ARES_SUCCESS) {
                request->promise.set_exception(MakeNotResolvedException(request->name, ares_strerror(request->status)));
                continue;
            }

            Response response;
            response.received_at = request->processed_at;
            // RFC2181 5.2: Consequently the use of differing TTLs in an RRSet is
            // hereby deprecated, the TTLs of all RRs in an RRSet must be the same.
            // [...] Should an authoritative source send such a malformed RRSet, the
            // client should treat the RRs for all purposes as if all TTLs in the
            // RRSet had been set to the value of the lowest TTL in the RRSet.
            //
            // NOTE: We're working with different RRSets here, but it's easier for
            // caching purposes to process them together.
            response.ttl = std::chrono::seconds::max();
            for (auto* node = request->addrinfo->nodes; node; node = node->ai_next) {
                response.addrs.emplace_back(node->ai_addr);
                if (response.ttl.count() > node->ai_ttl) {
                    response.ttl = std::chrono::seconds{node->ai_ttl};
                }
                LOG_DEBUG()
                    << request->name << " resolved to " << response.addrs.back() << " at " << response.received_at
                    << ", ttl=" << node->ai_ttl;
            }
            if (response.addrs.empty()) {
                request->promise.set_exception(MakeNotResolvedException(request->name, "Empty address list"));
                continue;
            }
            impl::SortAddrs(response.addrs);
            request->promise.set_value(std::move(response));
        }
        responses_queue.clear();
    }

    void ProcessSocketsToClose() {
        for (auto socket : sockets_to_close) {
            poller.Remove(socket);
            ::close(socket);
        }
        sockets_to_close.clear();
    }

    void InitChannel() {
        constexpr int kSockStateCbOptmask =
#if ARES_VERSION < 0x011400
            ARES_OPT_SOCK_STATE_CB;
#else
            0;
#endif
        constexpr int kOptmask =
            ARES_OPT_FLAGS | ARES_OPT_TIMEOUTMS | ARES_OPT_TRIES | ARES_OPT_DOMAINS | kSockStateCbOptmask |
            ARES_OPT_LOOKUPS;
        struct ares_options options {};
        options.flags =
            ARES_FLAG_STAYOPEN |  // do not close idle sockets
            ARES_FLAG_NOSEARCH |  // do not use search domains
            ARES_FLAG_NOALIASES;  // ignore HOSTALIASES from env
        options.timeout = query_timeout.count();
        options.tries = query_attempts;
        options.domains = nullptr;
        options.ndomains = 0;
        options.sock_state_cb = &Impl::SockStateCallback;
        options.sock_state_cb_data = this;
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
        options.lookups = const_cast<char*>("b");  // network lookups only

        {
            auto channel_scope = channel.Use();
            channel_scope->reset();
        }

        channel =
            utils::Async(fs_task_processor, "net-resolver-init", [&options] {
                ares_channel native_channel = nullptr;
                const int init_ret = ::ares_init_options(&native_channel, &options, kOptmask);
                if (init_ret != ARES_SUCCESS) {
                    throw ResolverException(fmt::format("Failed to create ares channel: {}", ::ares_strerror(init_ret))
                    );
                }
                return impl::ChannelPtr{native_channel};
            }).Get();

        auto channel_scope = channel.Use();
#if ARES_VERSION >= 0x011400
        ::ares_set_socket_functions(channel_scope->get(), &socket_functions, this);
#endif

        if (!servers_csv.empty()) {
            const int set_servers_ret = ::ares_set_servers_ports_csv(channel_scope->get(), servers_csv.c_str());
            if (set_servers_ret != ARES_SUCCESS) {
                throw ResolverException(
                    fmt::format("Cannot install custom server list: {}", ::ares_strerror(set_servers_ret))
                );
            }
        }
    }

    void Worker() {
        static constexpr struct ares_addrinfo_hints kHints {
            /*ai_flags=*/ARES_AI_NUMERICSERV | ARES_AI_NOSORT,
                /*ai_family=*/AF_UNSPEC, /*ai_socktype=*/0, /*ai_protocol=*/0
        };

        moodycamel::ConsumerToken requests_queue_token{requests_queue};
        std::vector<std::unique_ptr<Request>> current_requests;
        while (!engine::current_task::ShouldCancel()) {
            current_requests.clear();
            requests_queue.try_dequeue_bulk(requests_queue_token, std::back_inserter(current_requests), -1);
            for (auto& req : current_requests) {
                const auto* name_c_str = req->name.c_str();
                auto channel_scope = channel.Use();
                ::ares_getaddrinfo(
                    channel_scope->get(),
                    name_c_str,
                    nullptr,
                    &kHints,
                    &AddrinfoCallback,
                    req.release()
                );
            }

#if ARES_VERSION >= 0x011c00
            ProcessSvcbRequests();
#endif
            AddSocketEventsToPoller();
            PollEvents();
            {
                // process timeouts even if no events
                auto channel_scope = channel.Use();
                ::ares_process_fd(channel_scope->get(), ARES_SOCKET_BAD, ARES_SOCKET_BAD);
            }

            ProcessResponses();
            ProcessSocketsToClose();
        }
    }
};

NetResolver::NetResolver(
    engine::TaskProcessor& fs_task_processor,
    std::chrono::milliseconds query_timeout,
    int query_attempts,
    const std::vector<std::string>& custom_servers
)
    : impl_{std::make_unique<
          Impl>(fs_task_processor, query_timeout, query_attempts, fmt::to_string(fmt::join(custom_servers, ",")))}
{
    static const impl::GlobalInitializer kInitCAres;

    if (query_timeout.count() < 0 || query_timeout.count() > std::numeric_limits<int>::max()) {
        throw ResolverException(
            "Invalid network resolver config: timeout must be positive and less "
            "than 24 days"
        );
    }

    if (query_attempts < 1) {
        throw ResolverException("Invalid network resolver config: number of attempts must be positive");
    }

    impl_->InitChannel();

    // NOLINTNEXTLINE(cppcoreguidelines-slicing)
    impl_->worker_task = engine::AsyncNoTracing([this] { impl_->Worker(); });
}

NetResolver::~NetResolver() = default;

engine::Future<NetResolver::Response> NetResolver::Resolve(std::string name) {
    auto request = std::make_unique<Impl::Request>(*impl_, std::move(name));
    auto future = request->promise.get_future();
    impl_->requests_queue.enqueue(std::move(request));
    impl_->poller.Interrupt();
    return future;
}

engine::Future<SvcbResponse> NetResolver::ResolveSvcb(std::string name) {
#if ARES_VERSION >= 0x011c00
    auto request = std::make_unique<Impl::SvcbRequest>();
    request->name = std::move(name);
    auto future = request->promise.get_future();
    impl_->svcb_requests_queue.enqueue(std::move(request));
    impl_->poller.Interrupt();
    return future;
#else
    static_cast<void>(name);
    throw InvalidConfigException{"SVCB discovery requires c-ares >= 1.28"};
#endif
}

}  // namespace clients::dns

USERVER_NAMESPACE_END
