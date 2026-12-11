#include <userver/clients/dns/resolver.hpp>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <string_view>

#include <clients/dns/file_resolver.hpp>
#include <clients/dns/helpers.hpp>
#include <clients/dns/net_resolver.hpp>
#include <userver/cache/nway_lru_cache.hpp>
#include <userver/clients/dns/exception.hpp>
#include <userver/concurrent/mutex_set.hpp>
#include <userver/engine/async.hpp>
#include <userver/logging/log.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/from_string.hpp>
#include <userver/utils/impl/wait_token_storage.hpp>
#include <userver/utils/mock_now.hpp>
#include <userver/utils/resource_scopes.hpp>
#include <userver/utils/statistics/storage.hpp>
#include <userver/utils/text_light.hpp>
#include <userver/utils/zstring_view.hpp>

USERVER_NAMESPACE_BEGIN

namespace clients::dns {
namespace {

constexpr std::string_view kDnsReplySource = "dns_reply_source";

std::optional<engine::io::Sockaddr> ParseIpV4Addr(utils::zstring_view ip) {
    // inet_pton accepts formats other than ddd.ddd.ddd.ddd on some systems
    // so additional checks are necessary.
    size_t dots_count = 0;
    for (const char c : ip) {
        if (c == '.') {
            ++dots_count;
        } else if (!std::isdigit(c)) {
            return {};
        }
    }
    if (dots_count != 3) {
        return {};
    }

    engine::io::Sockaddr saddr;
    auto* sa = saddr.As<sockaddr_in>();
    sa->sin_family = AF_INET;

    if (inet_pton(AF_INET, ip.c_str(), &sa->sin_addr) != 1) {
        return {};
    }
    LOG_TRACE() << "Parsed '" << ip << "' as a numeric IPv4 address";
    return saddr;
}

std::optional<engine::io::Sockaddr> ParseIpV6Addr(utils::zstring_view ip) {
    engine::io::Sockaddr saddr;
    auto* sa = saddr.As<sockaddr_in6>();
    sa->sin6_family = AF_INET6;

    if (inet_pton(AF_INET6, ip.c_str(), &sa->sin6_addr) != 1) {
        return {};
    }
    LOG_TRACE() << "Parsed '" << ip << "' as a numeric IPv6 address";
    return saddr;
}

std::optional<engine::io::Sockaddr> ParseNumericAddr(utils::zstring_view name) {
    std::optional<engine::io::Sockaddr> result;
    if (name.size() < 2) {
        return result;
    }

    if (name.front() == '[' && name.back() == ']') {
        // Now the only format we're expecting is [<IPv6>].
        // So if parsing fails, we throw an exception.
        result = ParseIpV6Addr(std::string{name.substr(1, name.size() - 2)});
        if (!result) {
            throw NotResolvedException{fmt::format("Malformed IPv6 address: '{}'", name)};
        }
    }

    if (!result) {
        result = ParseIpV6Addr(name);
    }
    if (!result) {
        result = ParseIpV4Addr(name);
    }

    return result;
}

void CheckValidDomainName(std::string_view name) {
    // Not exhaustive, just quick character set check.
    for (const char c : name) {
        if (c != '.' && c != '-' && !std::isdigit(c) &&
            // not using isalpha/isalnum here as only ASCII is allowed
            !(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z'))
        {
            throw NotResolvedException{fmt::format("Invalid domain name: '{}'", name)};
        }
    }
}

bool IsInDomain(std::string_view name, std::string_view domain) {
    if (name.empty()) {
        return false;
    }

    // ignore root domain
    if (name.back() == '.') {
        name.remove_suffix(1);
    }

    const auto dotpos = name.rfind('.');
    const auto tld = (dotpos == std::string_view::npos) ? name : name.substr(dotpos + 1);

    return tld == domain;
}

const AddrVector& LocalhostAddrs() {
    static const AddrVector kLocalhostAddrs = {
        engine::io::Sockaddr::MakeLoopbackAddress(),
        engine::io::Sockaddr::MakeIPv4LoopbackAddress(),
    };

    return kLocalhostAddrs;
}

AddrVector ReadSvcbHints(const SvcbRecord& record) {
    constexpr std::uint16_t kIpv4Hint = 4;
    constexpr std::uint16_t kIpv6Hint = 6;
    AddrVector result;
    for (const auto key : {kIpv6Hint, kIpv4Hint}) {
        const auto it = record.params.find(key);
        if (it == record.params.end()) {
            continue;
        }
        const auto size = key == kIpv4Hint ? sizeof(in_addr) : sizeof(in6_addr);
        const auto& value = it->second;
        if (value.empty() || value.size() % size) {
            throw NotResolvedException{"Malformed SVCB address hint"};
        }
        for (std::size_t i = 0; i < value.size(); i += size) {
            engine::io::Sockaddr addr;
            if (key == kIpv4Hint) {
                auto* sa = addr.As<sockaddr_in>();
                sa->sin_family = AF_INET;
                std::memcpy(&sa->sin_addr, value.data() + i, size);
            } else {
                auto* sa = addr.As<sockaddr_in6>();
                sa->sin6_family = AF_INET6;
                std::memcpy(&sa->sin6_addr, value.data() + i, size);
            }
            result.push_back(addr);
        }
    }
    return result;
}

}  // namespace

enum class FailureMode { kIgnore, kCache };

class Resolver::Impl {
public:
    struct NetCacheResult {
        enum class Status {
            kMiss,
            kHitReply,
            kHitReplyWithUpdate,
            kHitFailure,
        };

        Status status{Status::kMiss};
        AddrVector addrs;
    };

    Impl(engine::TaskProcessor& fs_task_processor, const ::userver::static_config::DnsClient& config);
    ~Impl();

    const LookupSourceCounters& GetLookupSourceCounters() const;

    void ReloadHosts();
    void FlushNetworkCache();
    void FlushNetworkCache(const std::string& name);

    AddrVector QueryFileCache(const std::string& name);
    NetCacheResult QueryNetCache(const std::string& name);

    SvcbResponse ResolveSvcb(const std::string& name, engine::Deadline deadline);

    void CacheSvcbAddresses(const SvcbResponse& response);

    auto GetUpdateMutex(const std::string& name);
    void AccountNetUpdateFailure();

    template <typename Mutex>
    AddrVector DoForegroundQuery(
        std::unique_lock<Mutex>& lock,
        Mutex&& mutex,
        const std::string& name,
        engine::Deadline deadline
    );

    template <typename Mutex>
    void StartBackgroundQuery(std::unique_lock<Mutex>& lock, Mutex&& mutex, const std::string& name);

private:
    struct NetCacheEntry {
        AddrVector addrs;
        std::chrono::steady_clock::time_point expiration;
        bool is_failure{false};
        bool is_hint{false};
    };

    template <typename Mutex>
    void MoveQueryToBackground(
        std::unique_lock<Mutex>& lock,
        Mutex&& mutex,
        engine::Future<NetResolver::Response>&& future,
        const std::string& name,
        FailureMode failure_mode
    );

    template <typename Mutex>
    void FinishNetUpdate(
        std::unique_lock<Mutex>& lock,
        engine::Future<NetResolver::Response>&& future,
        const std::string& name,
        AddrVector* addrs,
        FailureMode failure_mode
    );

    LookupSourceCounters source_counters_;
    FileResolver file_resolver_;
    NetResolver net_resolver_;
    const std::chrono::milliseconds net_cache_update_margin_;
    const std::chrono::milliseconds net_cache_max_reply_ttl_;
    const std::chrono::milliseconds net_cache_failure_ttl_;
    cache::NWayLRU<std::string, NetCacheEntry> net_cache_;
    concurrent::MutexSet<std::string> net_cache_update_mutexes_;
    utils::impl::WaitTokenStorage wait_token_storage_;
};

Resolver::Impl::Impl(engine::TaskProcessor& fs_task_processor, const ::userver::static_config::DnsClient& config)
    : file_resolver_{fs_task_processor, config.hosts_file_path, config.hosts_file_update_interval},
      net_resolver_{
          fs_task_processor,
          config.network_timeout,
          config.network_attempts,
          config.network_custom_servers.value_or(std::vector<std::string>{})
      },
      net_cache_update_margin_{config.network_timeout},
      net_cache_max_reply_ttl_{config.cache_max_reply_ttl},
      net_cache_failure_ttl_{config.cache_failure_ttl},
      net_cache_{config.cache_ways, config.cache_size_per_way},
      net_cache_update_mutexes_(config.cache_ways)
{}

Resolver::Impl::~Impl() { wait_token_storage_.WaitForAllTokens(); }

const Resolver::LookupSourceCounters& Resolver::Impl::GetLookupSourceCounters() const { return source_counters_; }

void Resolver::Impl::ReloadHosts() { file_resolver_.ReloadHosts(); }

void Resolver::Impl::FlushNetworkCache() { net_cache_.Invalidate(); }

void Resolver::Impl::FlushNetworkCache(const std::string& name) { net_cache_.InvalidateByKey(name); }

AddrVector Resolver::Impl::QueryFileCache(const std::string& name) {
    auto addrs = file_resolver_.Resolve(name);
    if (!addrs.empty()) {
        ++source_counters_.file;
    }
    return addrs;
}

Resolver::Impl::NetCacheResult Resolver::Impl::QueryNetCache(const std::string& name) {
    NetCacheResult result;

    const auto now = utils::datetime::MockSteadyNow();
    const auto cached = net_cache_.Get(name);
    if (!cached) {
        return result;
    }

    if (cached->is_failure) {
        if (cached->expiration >= now) {
            ++source_counters_.cached_failure;
            result.status = NetCacheResult::Status::kHitFailure;
        }
        return result;
    }

    result.addrs = cached->addrs;
    if (cached->expiration >= now) {
        ++source_counters_.cached;
    } else {
        ++source_counters_.cached_stale;
    }

    if (cached->expiration - now >= net_cache_update_margin_) {
        result.status = NetCacheResult::Status::kHitReply;
    } else {
        result.status = NetCacheResult::Status::kHitReplyWithUpdate;
    }

    return result;
}

auto Resolver::Impl::GetUpdateMutex(const std::string& name) { return net_cache_update_mutexes_.GetMutexForKey(name); }

void Resolver::Impl::AccountNetUpdateFailure() { ++source_counters_.network_failure; }

template <typename Mutex>
AddrVector Resolver::Impl::DoForegroundQuery(
    std::unique_lock<Mutex>& lock,
    Mutex&& mutex,
    const std::string& name,
    engine::Deadline deadline
) {
    UINVARIANT(lock, "Foreground query doesn't have a lock");
    UASSERT(lock.mutex() == &mutex);

    LOG_TRACE() << "Resolving '" << name << "' in foreground";
    auto future = net_resolver_.Resolve(name);
    auto future_status = future.wait_until(deadline);
    if (future_status != engine::FutureStatus::kReady) {
        LOG_TRACE() << "Sending query for '" << name << "' to background";
        MoveQueryToBackground(lock, std::forward<Mutex>(mutex), std::move(future), name, FailureMode::kCache);
        // not updating counters here as the request lives on in the background
        if (future_status == engine::FutureStatus::kTimeout) {
            throw NotResolvedException{"Resolving '" + name + "' timed out"};
        }
        throw NotResolvedException{"Resolving '" + name + "' interrupted"};
    }
    AddrVector addrs;
    FinishNetUpdate(lock, std::move(future), name, &addrs, FailureMode::kCache);
    return addrs;
}

template <typename Mutex>
void Resolver::Impl::StartBackgroundQuery(std::unique_lock<Mutex>& lock, Mutex&& mutex, const std::string& name) {
    UASSERT(lock.mutex() == &mutex);
    if (!lock && !lock.try_lock()) {
        LOG_TRACE() << "Record for '" << name << "' is already updating, skipping";
        return;
    }
    LOG_TRACE() << "Updating record for '" << name << "' in background";
    auto future = net_resolver_.Resolve(name);
    MoveQueryToBackground(lock, std::forward<Mutex>(mutex), std::move(future), name, FailureMode::kIgnore);
}

template <typename Mutex>
void Resolver::Impl::MoveQueryToBackground(
    std::unique_lock<Mutex>& lock,
    Mutex&& mutex,
    engine::Future<NetResolver::Response>&& future,
    const std::string& name,
    FailureMode failure_mode
) {
    UASSERT(lock);
    UASSERT(lock.mutex() == &mutex);
    engine::DetachUnscopedUnsafe(engine::CriticalAsyncNoTracing(
        [token = wait_token_storage_.GetToken(), this, name, failure_mode](auto&& mutex, auto&& future) {
            std::unique_lock lock{mutex, std::adopt_lock};
            this->FinishNetUpdate(lock, std::forward<decltype(future)>(future), name, nullptr, failure_mode);
        },
        std::forward<Mutex>(mutex),
        std::move(future)
    ));
    lock.release();
}

// See RFC8767:
//  - TTL is considered to be an 32-bit unsigned integer
//  - TTL of zero should not be cached
//  - TTL should be capped (we use minutes instead of days though)
//  - Stale records may be used and recommended to have a TTL of 30 seconds
template <typename Mutex>
void Resolver::Impl::FinishNetUpdate(
    std::unique_lock<Mutex>& lock,
    engine::Future<NetResolver::Response>&& future,
    const std::string& name,
    AddrVector* addrs,
    FailureMode failure_mode
) {
    UASSERT(lock);
    NetResolver::Response response;
    try {
        response = future.get();
    } catch (const ResolverException& ex) {
        LOG_LIMITED_ERROR() << "Resolving of '" << name << "' failed: " << ex;
        if (failure_mode == FailureMode::kCache) {
            LOG_TRACE() << "Caching failure for '" << name << '\'';
            net_cache_.Put(name, NetCacheEntry{{}, utils::datetime::MockSteadyNow() + net_cache_failure_ttl_, true});
        }
        ++source_counters_.network_failure;
        throw;
    }

    const auto effective_ttl =
        std::min<std::chrono::milliseconds>(response.ttl, net_cache_max_reply_ttl_) +
        (response.received_at - utils::datetime::MockNow());
    if (addrs) {
        *addrs = response.addrs;
    }
    if (effective_ttl.count() > 0) {
        LOG_TRACE() << "Updating cache for '" << name << '\'';
        net_cache_
            .Put(name, NetCacheEntry{std::move(response.addrs), utils::datetime::MockSteadyNow() + effective_ttl});
    } else {
        LOG_TRACE() << "Skipping cache update for '" << name << '\'';
    }
    ++source_counters_.network;
}

Resolver::Resolver(engine::TaskProcessor& fs_task_processor, const ::userver::static_config::DnsClient& config)
    : impl_(fs_task_processor, config)
{}

Resolver::~Resolver() = default;

AddrVector Resolver::Resolve(const std::string& name, engine::Deadline deadline) {
    {
        auto opt_addr = ParseNumericAddr(name);
        if (opt_addr) {
            return {*opt_addr};
        }
    }

    CheckValidDomainName(name);

    // RFC6761 considerations
    if (IsInDomain(name, "localhost")) {
        return LocalhostAddrs();
    }
    if (IsInDomain(name, "invalid")) {
        throw NotResolvedException("Not resolving special name '" + name + '\'');
    }

    {
        auto file_addrs = impl_->QueryFileCache(name);
        if (!file_addrs.empty()) {
            return file_addrs;
        }
    }

    auto net_result = impl_->QueryNetCache(name);

    if (net_result.status == Impl::NetCacheResult::Status::kHitReply) {
        return std::move(net_result.addrs);
    }

    auto mutex = impl_->GetUpdateMutex(name);
    std::unique_lock lock{mutex, std::defer_lock};
    if (net_result.status == Impl::NetCacheResult::Status::kMiss) {
        // synchronize with possible parallel updates
        if (deadline.IsReachable()) {
            [[maybe_unused]] auto lock_result = lock.try_lock_for(deadline.TimeLeft());
        } else {
            lock.lock();
        }
        if (!lock) {
            impl_->AccountNetUpdateFailure();
            throw NotResolvedException{"Resolving '" + name + "' timed out (lock)"};
        }

        net_result = impl_->QueryNetCache(name);
    }

    switch (net_result.status) {
        case Impl::NetCacheResult::Status::kMiss:
            return impl_->DoForegroundQuery(lock, std::move(mutex), name, deadline);

        case Impl::NetCacheResult::Status::kHitReplyWithUpdate:
            impl_->StartBackgroundQuery(lock, std::move(mutex), name);
            [[fallthrough]];
        case Impl::NetCacheResult::Status::kHitReply:
            return std::move(net_result.addrs);

        case Impl::NetCacheResult::Status::kHitFailure:
            throw NotResolvedException{"Not resolving '" + name + "' because of prior failure"};
    }

    UINVARIANT(false, "Unexpected cache result status");
    // never reaches
    return LocalhostAddrs();
}

const Resolver::LookupSourceCounters& Resolver::GetLookupSourceCounters() const {
    return impl_->GetLookupSourceCounters();
}

SvcbResponse Resolver::Impl::ResolveSvcb(const std::string& name, engine::Deadline deadline) {
    auto future = net_resolver_.ResolveSvcb(name);
    try {
        if (future.wait_until(deadline) != engine::FutureStatus::kReady) {
            throw NotResolvedException{"SVCB lookup timed out or was cancelled"};
        }
        auto response = future.get();
        CacheSvcbAddresses(response);
        ++source_counters_.network;
        return response;
    } catch (const ResolverException&) {
        ++source_counters_.network_failure;
        throw;
    }
}

void Resolver::Impl::CacheSvcbAddresses(const SvcbResponse& response) {
    if (net_cache_max_reply_ttl_.count() <= 0) {
        return;
    }
    // Validate all hints before making any cache changes.
    std::map<std::string, AddrVector> hints;
    for (const auto& record : response.records) {
        if (!record.priority || record.target == ".") {
            continue;
        }
        auto name = record.target;
        if (!utils::text::IsAscii(name)) {
            throw NotResolvedException{"Non-ASCII SVCB target"};
        }
        utils::text::AsciiToLower(name);
        if (!name.empty() && name.back() == '.') {
            name.pop_back();
        }
        auto& addrs = hints[name];
        const auto values = ReadSvcbHints(record);
        addrs.insert(addrs.end(), values.begin(), values.end());
    }
    for (auto& [name, addrs] : hints) {
        auto mutex = GetUpdateMutex(name);
        std::unique_lock lock{mutex, std::try_to_lock};
        if (!lock) {
            continue;
        }
        const auto cached = net_cache_.Get(name);
        if (cached && !cached->is_failure && !cached->is_hint && !cached->addrs.empty()) {
            continue;
        }
        const auto additional = response.additional.find(name);
        auto ttl = std::chrono::milliseconds{0};
        if (additional != response.additional.end()) {
            addrs = additional->second.addrs;
            ttl = std::min<std::chrono::milliseconds>(additional->second.ttl, net_cache_max_reply_ttl_);
            if (ttl.count() <= 0) {
                continue;  // TTL zero must not populate the shared address cache.
            }
        }
        if (!addrs.empty()) {
            // Hints deliberately have an expired cache deadline: Resolve returns
            // them immediately and starts an ordinary A/AAAA query in background.
            net_cache_.Put(name, NetCacheEntry{
                std::move(addrs), utils::datetime::MockSteadyNow() + ttl, false,
                additional == response.additional.end()
            });
        }
    }
}

SvcbResponse Resolver::ResolveSvcb(const std::string& name, engine::Deadline deadline) {
    if (name.empty() ||
        name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.") !=
            std::string::npos)
    {
        throw NotResolvedException{"Invalid SVCB owner name"};
    }
    return impl_->ResolveSvcb(name, deadline);
}

void Resolver::ReloadHosts() { impl_->ReloadHosts(); }

void Resolver::FlushNetworkCache() { impl_->FlushNetworkCache(); }

void Resolver::FlushNetworkCache(const std::string& name) { impl_->FlushNetworkCache(name); }

void Resolver::WriteMetrics(utils::statistics::Writer& writer) const {
    const auto& counters = GetLookupSourceCounters();
    writer.ValueWithLabels(counters.file, {kDnsReplySource, "file"});
    writer.ValueWithLabels(counters.cached, {kDnsReplySource, "cached"});
    writer.ValueWithLabels(counters.cached_stale, {kDnsReplySource, "cached-stale"});
    writer.ValueWithLabels(counters.cached_failure, {kDnsReplySource, "cached-failure"});
    writer.ValueWithLabels(counters.network, {kDnsReplySource, "network"});
    writer.ValueWithLabels(counters.network_failure, {kDnsReplySource, "network-failure"});
}

}  // namespace clients::dns

USERVER_NAMESPACE_END
