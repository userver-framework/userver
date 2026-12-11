#include <storages/postgres/detail/svcb_discovery.hpp>

#include <algorithm>
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string_view>
#include <utility>

#include <storages/postgres/detail/dsn.hpp>
#include <userver/clients/dns/resolver.hpp>
#include <userver/logging/log.hpp>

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
    if (keys.empty() || keys.size() % 2) {
        return false;
    }
    std::uint16_t previous = 0;
    for (std::size_t i = 0; i < keys.size(); i += 2) {
        const auto key = ReadUint16(std::string_view{keys}.substr(i, 2));
        if (key <= previous || (key != kPort && key != kIpv4Hint && key != kIpv6Hint) || !record.params.count(key)) {
            return false;
        }
        previous = key;
    }
    return true;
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

void ValidateBootstrap(const DsnList& bootstrap) {
    if (bootstrap.empty()) {
        throw clients::dns::InvalidConfigException{"SVCB discovery needs a bootstrap DSN"};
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
    const Dsn& bootstrap, const clients::dns::SvcbResponse& response,
    const std::vector<std::string>& target_suffixes
) {
    auto default_port = OptionsFromDsn(bootstrap).port;
    if (default_port.empty()) {
        default_port = "5432";
    }
    // Priority is not a role or a tie-breaker in the existing SQL topology.
    // Keep membership canonical, including across priority-only DNS changes.
    std::set<std::pair<std::string, std::string>> endpoints;
    for (const auto& record : response.records) {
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
        if (!target_suffixes.empty() && std::none_of(target_suffixes.begin(), target_suffixes.end(), [&](const auto& suffix) {
                return *host == suffix || host->ends_with('.' + suffix);
            })) {
            throw clients::dns::NotResolvedException{"SVCB target is outside dns-svcb-target-suffixes"};
        }
        auto port = default_port;
        if (const auto it = record.params.find(kPort); it != record.params.end()) {
            if (it->second.size() != 2 || !ReadUint16(it->second)) {
                continue;
            }
            port = std::to_string(ReadUint16(it->second));
        }
        endpoints.emplace(std::move(*host), std::move(port));
    }
    // A one-host DSN list selects the existing Standalone implementation, which
    // assumes a primary. Do not change that implementation or let DNS select it.
    if (endpoints.size() < 2) {
        throw clients::dns::NotResolvedException{"SVCB discovery currently requires at least two compatible endpoints"};
    }
    DsnList result;
    result.reserve(endpoints.size());
    for (const auto& [host, port] : endpoints) {
        result.push_back(detail::WithEndpoint(bootstrap, host, port));
    }
    return result;
}

SvcbDiscovery::SvcbDiscovery(
    std::string owner, DsnList bootstrap, clients::dns::Resolver& resolver, Apply apply,
    std::vector<std::string> target_suffixes
)
    : owner_(std::move(owner)),
      target_suffixes_(std::move(target_suffixes)),
      resolver_(resolver),
      apply_(std::move(apply)),
      bootstrap_(std::move(bootstrap)),
      applied_(bootstrap_) {
    if (owner_.empty()) {
        throw clients::dns::InvalidConfigException{"dns-svcb-names entries must not be empty"};
    }
    ValidateBootstrap(bootstrap_);
    if (target_suffixes_.empty()) {
        const auto dot = owner_.find('.');
        if (dot == std::string::npos) {
            throw clients::dns::InvalidConfigException{"SVCB owner needs a parent domain or dns-svcb-target-suffixes"};
        }
        target_suffixes_.push_back(owner_.substr(dot + 1));
    }
    for (auto& suffix : target_suffixes_) {
        auto normalized = NormalizeHost(suffix);
        if (!normalized) {
            throw clients::dns::InvalidConfigException{"Invalid dns-svcb-target-suffixes entry"};
        }
        suffix = std::move(*normalized);
    }
}

SvcbDiscovery::~SvcbDiscovery() { task_.Stop(); }

void SvcbDiscovery::Start(std::string task_name) {
    auto period = std::chrono::milliseconds{kRetryPeriod};
    try {
        period = Refresh();
    } catch (const clients::dns::InvalidConfigException&) {
        throw;
    } catch (const std::exception& ex) {
        LOG_WARNING() << "Initial PostgreSQL SVCB discovery failed; keeping bootstrap hosts: " << ex;
    }
    USERVER_NAMESPACE::utils::PeriodicTask::Settings
        settings{period, USERVER_NAMESPACE::utils::PeriodicTask::Flags::kChaotic};
    settings.exception_period = kRetryPeriod;
    task_.Start(std::move(task_name), settings, [this] {
        const auto period = Refresh();
        auto settings = task_.GetCurrentSettings();
        settings.period = period;
        settings.distribution = period / 4;
        task_.SetSettings(settings);
    });
}

std::chrono::milliseconds SvcbDiscovery::Refresh() {
    auto response = resolver_.ResolveSvcb(owner_, engine::Deadline::FromDuration(kLookupTimeout));
    std::lock_guard lock{mutex_};
    auto dsns = detail::MakeSvcbDsnList(bootstrap_.front(), response, target_suffixes_);
    if (dsns != applied_) {
        apply_(dsns);
        applied_ = std::move(dsns);
    }
    last_response_ = std::move(response);
    return std::clamp(
        std::chrono::milliseconds{last_response_->ttl},
        std::chrono::milliseconds{1000},
        std::chrono::milliseconds{std::chrono::hours{1}}
    );
}

void SvcbDiscovery::UpdateBootstrap(DsnList bootstrap) {
    ValidateBootstrap(bootstrap);
    std::lock_guard lock{mutex_};
    auto dsns = last_response_ ? detail::MakeSvcbDsnList(bootstrap.front(), *last_response_, target_suffixes_) : bootstrap;
    if (dsns != applied_) {
        apply_(dsns);
        applied_ = std::move(dsns);
    }
    bootstrap_ = std::move(bootstrap);
}

}  // namespace storages::postgres::detail

USERVER_NAMESPACE_END
