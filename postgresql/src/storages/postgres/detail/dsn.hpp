#pragma once

#include <map>
#include <optional>
#include <string>
#include <utility>

#include <userver/clients/dns/common.hpp>
#include <userver/clients/dns/resolver_fwd.hpp>
#include <userver/engine/deadline.hpp>
#include <userver/rcu/rcu.hpp>
#include <userver/storages/postgres/dsn.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::postgres::detail {

// Replaces the endpoint without retaining a bootstrap hostaddr. All other
// connection options (including credentials and TLS verification) are preserved.
Dsn WithEndpoint(
    const Dsn& dsn,
    const std::string& host,
    const std::string& port,
    const clients::dns::AddrVector& addresses = {}
);

// Per-discovery suggestions, never inserted into the shared DNS cache or the
// DSNs used to identify pools. Shared with topology probes and pool connections.
class DsnAddressHints final {
public:
    explicit DsnAddressHints(std::string cluster_host) : cluster_host_(std::move(cluster_host)) {}

    struct Entry {
        clients::dns::AddrVector addresses;
        engine::Deadline expires;
    };
    using Entries = std::map<std::pair<std::string, std::string>, Entry>;

    void Update(Entries entries);

    Dsn Resolve(const Dsn& dsn, clients::dns::Resolver& resolver, engine::Deadline deadline) const;

private:
    const std::string cluster_host_;
    // Disengaged until the first usable SVCB response. An empty map still means discovery succeeded.
    rcu::Variable<std::optional<Entries>> entries_;
};

}  // namespace storages::postgres::detail

USERVER_NAMESPACE_END
