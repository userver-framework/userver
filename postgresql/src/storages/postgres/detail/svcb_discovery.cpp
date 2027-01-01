#include <storages/postgres/detail/svcb_discovery.hpp>

#include <netinet/in.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <string_view>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include <storages/postgres/detail/dsn.hpp>
#include <userver/clients/dns/resolver.hpp>
#include <userver/logging/log.hpp>
#include <userver/utils/ip.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::postgres::detail {

namespace {

constexpr std::uint16_t kMandatory = 0;
constexpr std::uint16_t kAlpn = 1;
constexpr std::uint16_t kNoDefaultAlpn = 2;
constexpr std::uint16_t kPort = 3;
constexpr std::uint16_t kIpv4Hint = 4;
constexpr std::uint16_t kEch = 5;
constexpr std::uint16_t kIpv6Hint = 6;
constexpr auto kLookupTimeout = std::chrono::seconds{1};
constexpr auto kRetryPeriod = std::chrono::seconds{5};

std::uint16_t ReadUint16(std::string_view value) {
    return (static_cast<std::uint16_t>(static_cast<unsigned char>(value[0])) << 8) |
           static_cast<unsigned char>(value[1]);
}

clients::dns::AddrVector ReadAddressHints(const clients::dns::SvcbRecord& record) {
    clients::dns::AddrVector result;
    for (const auto key : {kIpv6Hint, kIpv4Hint}) {
        const auto it = record.params.find(key);
        if (it == record.params.end()) {
            continue;
        }
        const auto size = key == kIpv4Hint ? sizeof(in_addr) : sizeof(in6_addr);
        if (it->second.empty() || it->second.size() % size) {
            throw clients::dns::NotResolvedException{"Malformed SVCB address hint"};
        }
        for (std::size_t i = 0; i < it->second.size(); i += size) {
            engine::io::Sockaddr addr;
            if (key == kIpv4Hint) {
                auto* sa = addr.As<sockaddr_in>();
                sa->sin_family = AF_INET;
                std::memcpy(&sa->sin_addr, it->second.data() + i, size);
            } else {
                auto* sa = addr.As<sockaddr_in6>();
                sa->sin6_family = AF_INET6;
                std::memcpy(&sa->sin6_addr, it->second.data() + i, size);
            }
            result.push_back(addr);
        }
    }
    return result;
}

bool HasSupportedParameters(const clients::dns::SvcbRecord& record) {
    // This binding does not negotiate ALPN or ECH.
    if (record.params.count(kAlpn) || record.params.count(kNoDefaultAlpn) || record.params.count(kEch)) {
        return false;
    }
    const auto mandatory = record.params.find(kMandatory);
    if (mandatory == record.params.end()) {
        return true;
    }
    const auto& keys = mandatory->second;
    for (std::size_t i = 0; i < keys.size(); i += 2) {
        const auto key = ReadUint16(std::string_view{keys}.substr(i, 2));
        if ((key != kPort && key != kIpv4Hint && key != kIpv6Hint) || !record.params.count(key)) {
            return false;
        }
    }
    return true;
}

void ValidateParameters(const clients::dns::SvcbRecord& record) {
    for (const auto& [key, value] : record.params) {
        bool valid = true;
        if (key == kPort) {
            valid = value.size() == sizeof(std::uint16_t);
        } else if (key == kIpv4Hint || key == kIpv6Hint) {
            const auto size = key == kIpv4Hint ? sizeof(in_addr) : sizeof(in6_addr);
            valid = !value.empty() && value.size() % size == 0;
        } else if (key == kNoDefaultAlpn) {
            valid = value.empty();
        } else if (key == kAlpn) {
            valid = !value.empty();
            for (std::size_t i = 0; valid && i < value.size();) {
                const auto length = static_cast<unsigned char>(value[i++]);
                valid = length > 0 && length <= value.size() - i;
                i += length;
            }
        } else if (key == kMandatory) {
            valid = !value.empty() && value.size() % sizeof(std::uint16_t) == 0;
            std::uint16_t previous = kMandatory;
            for (std::size_t i = 0; valid && i < value.size(); i += sizeof(std::uint16_t)) {
                const auto current = ReadUint16(std::string_view{value}.substr(i, sizeof(std::uint16_t)));
                valid = current > previous;
                previous = current;
            }
        }
        if (!valid) {
            throw clients::dns::NotResolvedException{"Malformed SVCB parameter; rejecting the entire RRset"};
        }
    }
}

std::optional<std::string> NormalizeHost(std::string host) {
    if (!host.empty() && host.back() == '.') {
        host.pop_back();
    }
    if (host.empty() || host.size() > 253) {
        return std::nullopt;
    }
    std::size_t label_size = 0;
    char previous = '.';
    for (char& c : host) {
        if (c == '.') {
            if (!label_size || previous == '-') {
                return std::nullopt;
            }
            label_size = 0;
        } else {
            if (!(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') && !(c >= '0' && c <= '9') && c != '-') {
                return std::nullopt;
            }
            if ((!label_size && c == '-') || ++label_size > 63) {
                return std::nullopt;
            }
            if (c >= 'A' && c <= 'Z') {
                c += 'a' - 'A';
            }
        }
        previous = c;
    }
    if (!label_size || previous == '-') {
        return std::nullopt;
    }
    return host;
}

std::string ServiceOwner(const DsnList& dsns) {
    if (dsns.size() != 1) {
        throw clients::dns::InvalidConfigException{"dns-svcb requires exactly one service DSN per shard"};
    }
    const auto host = NormalizeHost(OptionsFromDsn(dsns.front()).host);
    if (!host || host->find('.') == std::string::npos || USERVER_NAMESPACE::utils::ip::IsIpAddress(*host)) {
        throw clients::dns::InvalidConfigException{"dns-svcb requires a fully qualified cluster hostname in the DSN"};
    }
    return fmt::format("_postgresql.{}", *host);
}

std::string ClusterHost(std::string_view owner) {
    while (owner.starts_with('_')) {
        const auto dot = owner.find('.');
        if (dot == std::string_view::npos) {
            break;
        }
        owner.remove_prefix(dot + 1);
    }
    auto host = NormalizeHost(std::string{owner});
    if (!host || USERVER_NAMESPACE::utils::ip::IsIpAddress(*host)) {
        throw clients::dns::InvalidConfigException{"SVCB owner must contain a cluster hostname"};
    }
    return std::move(*host);
}

void ValidateBootstrap(const DsnList& bootstrap) {
    if (bootstrap.size() < 2) {
        throw clients::dns::InvalidConfigException{
            "dns-svcb-names requires at least two bootstrap DSNs to avoid Standalone mode"
        };
    }
    const auto expected = detail::WithEndpoint(bootstrap.front(), "bootstrap.invalid", "5432");
    for (const auto& dsn : bootstrap) {
        if (detail::WithEndpoint(dsn, "bootstrap.invalid", "5432") != expected) {
            throw clients::dns::InvalidConfigException{"SVCB bootstrap DSNs must have identical non-endpoint options"};
        }
    }
}

}  // namespace

DsnList MakeSvcbDsnList(
    const Dsn& bootstrap,
    const clients::dns::SvcbResponse& response,
    DsnAddressHints::Entries* address_hints,
    std::chrono::steady_clock::time_point received_at
) {
    auto default_port = OptionsFromDsn(bootstrap).port;
    if (default_port.empty()) {
        default_port = "5432";
    }
    // Priority is not a role or a tie-breaker in the existing SQL topology.
    // Keep membership canonical, including across priority-only DNS changes.
    std::map<std::pair<std::string, std::string>, clients::dns::AddrVector> endpoints;
    for (const auto& record : response.records) {
        ValidateParameters(record);
        if (!record.priority) {
            throw clients::dns::NotResolvedException{"SVCB AliasMode is not supported"};
        }
        if (!HasSupportedParameters(record)) {
            continue;
        }
        auto host = NormalizeHost(record.target);
        if (!host) {
            continue;
        }
        auto port = default_port;
        if (const auto it = record.params.find(kPort); it != record.params.end()) {
            if (!ReadUint16(it->second)) {
                continue;
            }
            port = std::to_string(ReadUint16(it->second));
        }
        auto hints = ReadAddressHints(record);
        const auto additional = response.additional.find(*host);
        if (additional != response.additional.end() && additional->second.ttl.count() > 0) {
            hints = additional->second.addrs;
        }
        auto& addresses = endpoints[{std::move(*host), std::move(port)}];
        addresses.insert(addresses.end(), hints.begin(), hints.end());
    }
    // A one-host DSN list selects the existing Standalone implementation, which
    // assumes a primary. Do not change that implementation or let DNS select it.
    if (endpoints.size() < 2) {
        throw clients::dns::NotResolvedException{"SVCB discovery currently requires at least two compatible endpoints"};
    }
    DsnList result;
    DsnAddressHints::Entries suggestions;
    result.reserve(endpoints.size());
    for (auto& [endpoint, addresses] : endpoints) {
        std::sort(addresses.begin(), addresses.end(), [](const auto& a, const auto& b) {
            return std::make_pair(a.Domain() == engine::io::AddrDomain::kInet, a.PrimaryAddressString()) <
                   std::make_pair(b.Domain() == engine::io::AddrDomain::kInet, b.PrimaryAddressString());
        });
        addresses.erase(
            std::unique(
                addresses.begin(),
                addresses.end(),
                [](const auto& a, const auto& b) { return a.PrimaryAddressString() == b.PrimaryAddressString(); }
            ),
            addresses.end()
        );
        result.push_back(detail::WithEndpoint(bootstrap, endpoint.first, endpoint.second));
        if (!addresses.empty()) {
            auto ttl = std::max(response.ttl, std::chrono::seconds{1});
            const auto additional = response.additional.find(endpoint.first);
            if (additional != response.additional.end() && additional->second.ttl.count() > 0) {
                ttl = std::min(ttl, additional->second.ttl);
            }
            suggestions.emplace(
                endpoint,
                DsnAddressHints::Entry{std::move(addresses), engine::Deadline::FromTimePoint(received_at + ttl)}
            );
        }
    }
    if (address_hints) {
        *address_hints = std::move(suggestions);
    }
    return result;
}

SvcbDiscovery::SvcbDiscovery(
    std::optional<std::string> owner,
    DsnList bootstrap,
    clients::dns::Resolver& resolver,
    Apply apply
)
    : owner_from_dsn_(!owner),
      owner_(owner ? std::move(*owner) : ServiceOwner(bootstrap)),
      resolver_(resolver),
      apply_(std::move(apply)),
      bootstrap_(std::move(bootstrap)),
      address_hints_(std::make_shared<DsnAddressHints>(ClusterHost(owner_))) {
    if (!owner_from_dsn_) {
        ValidateBootstrap(bootstrap_);
        applied_ = bootstrap_;
    }
}

SvcbDiscovery::~SvcbDiscovery() { task_.Stop(); }

std::shared_ptr<DsnAddressHints> SvcbDiscovery::GetAddressHints() const { return address_hints_; }

DsnList SvcbDiscovery::Prepare() {
    if (prepared_) {
        return applied_;
    }
    try {
        Refresh(Phase::kPrepare);
    } catch (const clients::dns::InvalidConfigException&) {
        throw;
    } catch (const std::exception& ex) {
        if (owner_from_dsn_) {
            // Passing the service name to Cluster would select Standalone and assume a primary.
            throw;
        }
        LOG_LIMITED_WARNING() << "Initial PostgreSQL SVCB discovery failed; keeping bootstrap hosts: " << ex;
    }
    prepared_ = true;
    return applied_;
}

void SvcbDiscovery::Start(std::string task_name, Apply apply) {
    {
        std::lock_guard lock{mutex_};
        if (apply) {
            apply_ = std::move(apply);
        }
        if (!apply_) {
            throw clients::dns::InvalidConfigException{"SVCB discovery needs an apply target before Start"};
        }
    }
    if (!prepared_) {
        const auto initial = Prepare();
        apply_(initial);
    }
    // Keep retry independent of a previous (possibly hour-long) TTL. Avoid
    // PeriodicTask jitter here: it is also applied to exception periods.
    std::chrono::milliseconds period;
    {
        std::lock_guard lock{mutex_};
        period = GetRefreshPeriod();
    }
    USERVER_NAMESPACE::utils::PeriodicTask::Settings settings{period, std::chrono::milliseconds{0}};
    settings.exception_period = kRetryPeriod;
    task_.Start(std::move(task_name), settings, [this] {
        auto period = std::chrono::milliseconds{kRetryPeriod};
        try {
            period = Refresh();
        } catch (const std::exception& ex) {
            LOG_LIMITED_WARNING() << "PostgreSQL SVCB refresh failed; keeping last good membership: " << ex;
        }
        auto settings = task_.GetCurrentSettings();
        settings.period = period;
        settings.distribution = std::chrono::milliseconds{0};
        task_.SetSettings(settings);
    });
}

std::chrono::milliseconds SvcbDiscovery::Refresh() { return Refresh(Phase::kRunning); }

std::chrono::milliseconds SvcbDiscovery::Refresh(Phase phase) {
    auto response = resolver_.ResolveSvcb(owner_, engine::Deadline::FromDuration(kLookupTimeout));
    const auto received_at = std::chrono::steady_clock::now();
    std::lock_guard lock{mutex_};
    DsnAddressHints::Entries suggestions;
    auto dsns = detail::MakeSvcbDsnList(bootstrap_.front(), response, &suggestions, received_at);
    address_hints_->Update(std::move(suggestions));
    if (dsns != applied_) {
        if (phase == Phase::kRunning) {
            apply_(dsns);
        }
        applied_ = std::move(dsns);
    }
    last_response_ = std::move(response);
    last_response_time_ = received_at;
    return GetRefreshPeriod();
}

std::chrono::milliseconds SvcbDiscovery::GetRefreshPeriod() const {
    if (!last_response_) {
        return kRetryPeriod;
    }
    auto period = std::clamp(
        std::chrono::milliseconds{last_response_->ttl},
        std::chrono::milliseconds{1000},
        std::chrono::milliseconds{std::chrono::hours{1}}
    );
    // Keep private suggestions available across their own TTL, without changing
    // membership or tracking DNS resolution progress in a shared mutable flag.
    for (const auto& [target, addresses] : last_response_->additional) {
        static_cast<void>(target);
        if (addresses.ttl.count() > 0) {
            period = std::min(period, std::chrono::milliseconds{addresses.ttl});
        }
    }
    return period;
}

void SvcbDiscovery::UpdateBootstrap(DsnList bootstrap) {
    if (owner_from_dsn_) {
        if (ServiceOwner(bootstrap) != owner_) {
            throw clients::dns::InvalidConfigException{"Restart the service to change the dns-svcb cluster name"};
        }
    } else {
        ValidateBootstrap(bootstrap);
    }
    std::lock_guard lock{mutex_};
    if (owner_from_dsn_ && !last_response_) {
        bootstrap_ = std::move(bootstrap);
        return;
    }
    DsnAddressHints::Entries suggestions;
    auto dsns =
        last_response_
            ? detail::MakeSvcbDsnList(bootstrap.front(), *last_response_, &suggestions, last_response_time_)
            : bootstrap;
    if (last_response_) {
        // Re-key addresses before apply opens connections; a secrets update
        // must not renew TTLs from the cached DNS response.
        address_hints_->Update(std::move(suggestions));
    }
    if (dsns != applied_) {
        apply_(dsns);
        applied_ = std::move(dsns);
    }
    bootstrap_ = std::move(bootstrap);
}

}  // namespace storages::postgres::detail

USERVER_NAMESPACE_END
