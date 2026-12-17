#include <userver/clients/http/client_core.hpp>

#include <chrono>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <utility>

#include <moodycamel/concurrentqueue.h>

#include <userver/crypto/openssl.hpp>
#include <userver/engine/async.hpp>
#include <userver/logging/log.hpp>
#include <userver/testsuite/http_allowed_urls_extra.hpp>
#include <userver/tracing/manager.hpp>
#include <userver/utils/algo.hpp>
#include <userver/utils/async.hpp>
#include <userver/utils/rand.hpp>
#include <userver/utils/string_literal.hpp>
#include <userver/utils/userver_info.hpp>

#include <clients/http/destination_statistics.hpp>
#include <clients/http/easy_wrapper.hpp>
#include <clients/http/statistics.hpp>
#include <clients/http/testsuite.hpp>
#include <curl-ev/easy.hpp>
#include <curl-ev/multi.hpp>
#include <curl-ev/ratelimit.hpp>
#include <engine/ev/thread_pool.hpp>

USERVER_NAMESPACE_BEGIN

namespace clients::http {
namespace {

constexpr utils::StringLiteral kIoThreadName = "curl";
constexpr std::chrono::minutes kEasyReinitPeriod{1};

// cURL accepts options as long, but we use size_t to avoid writing checks.
// Clamp too high values to LONG_MAX, it shouldn't matter for these magnitudes.
long ClampToLong(size_t value) { return std::min<size_t>(value, std::numeric_limits<long>::max()); }

const tracing::TracingManagerBase* GetTracingManager(const ClientSettings& settings) {
    if (settings.tracing_manager) {
        return settings.tracing_manager;
    }

    static const tracing::GenericTracingManager kNoopTracing{tracing::Format{0}, tracing::Format{0}};
    return &kNoopTracing;
}

}  // namespace

ClientCore::ClientCore(utils::impl::InternalTag, ClientSettings settings, engine::TaskProcessor& fs_task_processor)
    : deadline_propagation_config_(settings.deadline_propagation),
      cancellation_policy_(settings.cancellation_policy),
      destination_statistics_(std::make_shared<DestinationStatistics>()),
      statistics_(settings.io_threads),
      fs_task_processor_(fs_task_processor),
      user_agent_(utils::GetUserverIdentifier()),
      connect_rate_limiter_(std::make_shared<curl::ConnectRateLimiter>()),
      tracing_manager_(GetTracingManager(settings))
{
    const auto io_threads = settings.io_threads;
    const auto& thread_name_prefix = settings.thread_name_prefix;

    engine::ev::ThreadPoolConfig ev_config;
    ev_config.threads = io_threads;
    ev_config.thread_name.assign(
        thread_name_prefix.empty() ? std::string{kIoThreadName} : utils::StrCat(kIoThreadName, "-", thread_name_prefix)
    );
    thread_pool_ = std::make_unique<engine::ev::ThreadPool>(std::move(ev_config));

    ReinitEasy();

    multis_.reserve(io_threads);

    // libcurl synchronously reads some of /etc/* files.
    // As we want httpclient to be non-blocking, we have to shift curl's init code
    // to a fs task processor.
    engine::AsyncNoTracing(fs_task_processor_, [this, io_threads] {
        for (std::size_t i = 0; i < io_threads; ++i) {
            multis_.push_back(std::make_unique<curl::multi>(thread_pool_->NextThread(), connect_rate_limiter_));
        }
    }).Get();

    easy_reinit_task_.Start("http_easy_reinit", utils::PeriodicTask::Settings(kEasyReinitPeriod), [this] {
        ReinitEasy();
    });

    SetConfig({});
}

ClientCore::~ClientCore() {
    easy_reinit_task_.Stop();

    // We have to destroy *this only when all the requests are finished, because
    // otherwise `multis_` and `thread_pool_` are destroyed and pending requests
    // cause UB (e.g. segfault).
    //
    // We can not refcount *this in `EasyWrapper` because that leads to
    // destruction of `thread_pool_` in the thread of the thread pool (that's an
    // UB).
    //
    // Best solution so far: track the pending tasks and wait for them to drop to
    // zero.
    while (pending_tasks_) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    while (TryDequeueIdle());

    multis_.clear();
    thread_pool_.reset();
}

Request ClientCore::CreateRequest() {
    auto request = [this] {
        auto easy = TryDequeueIdle();
        if (easy) {
            auto idx = FindMultiIndex(easy->GetMulti());
            auto wrapper = impl::EasyWrapper{std::move(easy), *this};
            return Request{
                std::move(wrapper),
                RequestStats{statistics_[idx]},
                *destination_statistics_,
                resolver_,
                *tracing_manager_.GetBase()
            };
        } else {
            auto i = utils::RandRange(multis_.size());
            auto& multi = multis_[i];

            try {
                auto wrapper =
                    engine::AsyncNoTracing(fs_task_processor_, [this, &multi] {
                        return impl::EasyWrapper{easy_.Get()->GetBoundBlocking(*multi), *this};
                    }).Get();
                return Request{
                    std::move(wrapper),
                    RequestStats{statistics_[i]},
                    *destination_statistics_,
                    resolver_,
                    *tracing_manager_.GetBase()
                };
            } catch (engine::WaitInterruptedException&) {
                throw clients::http::CancelException("wait interrupted", {}, ErrorKind::kCancel);
            } catch (engine::TaskCancelledException&) {
                throw clients::http::CancelException("task cancelled", {}, ErrorKind::kCancel);
            }
        }
    }();

    if (testsuite_config_) {
        request.SetTestsuiteConfig(testsuite_config_);
    }
    if (allowed_urls_extra_) {
        request.SetAllowedUrlsExtra(allowed_urls_extra_->GetAllowedUrlsExtra());
    }

    if (user_agent_) {
        request.user_agent(*user_agent_);
    }

    request.SetDeadlinePropagationConfig(deadline_propagation_config_);
    request.SetCancellationPolicy(cancellation_policy_);

    return request;
}

void ClientCore::SetMultiplexingEnabled(bool enabled) {
    for (auto& multi : multis_) {
        multi->SetMultiplexingEnabled(enabled);
    }
}

void ClientCore::SetMaxHostConnections(size_t max_host_connections) {
    for (auto& multi : multis_) {
        multi->SetMaxHostConnections(ClampToLong(max_host_connections));
    }
}

void ClientCore::SetDnsResolver(clients::dns::Resolver* resolver) { resolver_ = resolver; }

std::size_t ClientCore::GetActiveRequestCountDebug() const { return pending_tasks_.load(); }

void ClientCore::ReinitEasy() {
    easy_.Set(utils::CriticalAsync(fs_task_processor_, "http_easy_reinit", &curl::easy::CreateBlocking).Get());
}

InstanceStatistics ClientCore::GetMultiStatistics(size_t n) const {
    UASSERT(n < statistics_.size());
    InstanceStatistics s(statistics_[n]);

    /* Update statistics from multi in place */
    const auto& multi_stats = multis_[n]->Statistics();

    /* There is a race between close/open updates, so at least make open>=close
     * to observe non-negative current socket count. */
    s.multi.socket_close.value = multi_stats.close_socket_total();
    s.multi.socket_open.value = multi_stats.open_socket_total();
    s.multi.current_load = multi_stats.get_busy_storage().GetCurrentLoad();
    s.multi.socket_ratelimit.value = multi_stats.socket_ratelimited_total();
    return s;
}

size_t ClientCore::FindMultiIndex(const curl::multi* multi) const {
    for (size_t i = 0; i < multis_.size(); i++) {
        if (multis_[i].get() == multi) {
            return i;
        }
    }
    UASSERT_MSG(false, "Unknown multi");
    throw std::logic_error("Unknown multi");
}

PoolStatistics ClientCore::GetPoolStatistics() const {
    PoolStatistics stats;
    stats.multi.reserve(multis_.size());
    for (size_t i = 0; i < multis_.size(); i++) {
        stats.multi.push_back(GetMultiStatistics(i));
    };
    return stats;
}

void ClientCore::SetDestinationMetricsAutoMaxSize(size_t max_size) {
    destination_statistics_->SetAutoMaxSize(max_size);
}

const DestinationStatistics& ClientCore::GetDestinationStatistics() const { return *destination_statistics_; }

void ClientCore::PushIdleEasy(std::shared_ptr<curl::easy>&& easy) noexcept {
    try {
        easy->reset();
        idle_queue_->enqueue(std::move(easy));
    } catch (const std::exception& e) {
        LOG_ERROR() << e;
    }

    DecPending();
}

std::shared_ptr<curl::easy> ClientCore::TryDequeueIdle() noexcept {
    std::shared_ptr<curl::easy> result;
    if (!idle_queue_->try_dequeue(result)) {
        return {};
    }
    return result;
}

void ClientCore::SetTestsuiteConfig(TestsuiteConfig&& config) {
    LOG_INFO() << "http client: configured for testsuite";
    testsuite_config_ = std::make_shared<const TestsuiteConfig>(std::move(config));
}

void ClientCore::SetAllowedUrlsExtra(std::shared_ptr<const testsuite::HttpAllowedUrlsExtra> urls) {
    allowed_urls_extra_ = std::move(urls);
}

void ClientCore::SetConfig(const impl::Config& config) {
    const auto pool_size = ClampToLong(config.connection_pool_size / multis_.size());
    if (pool_size * multis_.size() != config.connection_pool_size) {
        LOG_DEBUG()
            << "SetConnectionPoolSize() rounded pool size for each multi (" << config.connection_pool_size << "/"
            << multis_.size() << " rounded to " << pool_size << ")";
    }
    for (auto& multi : multis_) {
        multi->SetConnectionCacheSize(pool_size);
    }

    connect_rate_limiter_->SetGlobalHttpLimits(config.throttle.http_connect_limit, config.throttle.http_connect_rate);
    connect_rate_limiter_
        ->SetGlobalHttpsLimits(config.throttle.https_connect_limit, config.throttle.https_connect_rate);
    connect_rate_limiter_
        ->SetPerHostLimits(config.throttle.per_host_connect_limit, config.throttle.per_host_connect_rate);
}

void ClientCore::ResetUserAgent(std::optional<std::string> user_agent) {
    if (user_agent && !curl::IsValidHeaderPart(*user_agent)) {
        throw std::invalid_argument("Invalid User-Agent header value: remove CR, LF and NUL");
    }
    user_agent_ = std::move(user_agent);
}

}  // namespace clients::http

USERVER_NAMESPACE_END
