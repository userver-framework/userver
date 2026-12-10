#pragma once

#include <chrono>
#include <functional>
#include <optional>
#include <string>

#include <userver/clients/dns/resolver_fwd.hpp>
#include <userver/clients/dns/svcb.hpp>
#include <userver/engine/mutex.hpp>
#include <userver/storages/postgres/dsn.hpp>
#include <userver/utils/periodic_task.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::postgres::detail {

// Experimental PostgreSQL binding: all compatible ServiceMode records describe
// cluster membership; priority orders candidates but does not determine roles.
DsnList MakeSvcbDsnList(const Dsn& bootstrap, const clients::dns::SvcbResponse& response);

class SvcbDiscovery final {
public:
    using Apply = std::function<void(const DsnList&)>;

    SvcbDiscovery(std::string owner, DsnList bootstrap, clients::dns::Resolver& resolver, Apply apply);
    ~SvcbDiscovery();

    void Start(std::string task_name);

    void UpdateBootstrap(DsnList bootstrap);

    // Performs one bounded lookup. Errors leave the last successfully applied
    // membership unchanged. Also used before starting the background task.
    std::chrono::milliseconds Refresh();

private:
    const std::string owner_;
    clients::dns::Resolver& resolver_;
    const Apply apply_;
    engine::Mutex mutex_;
    DsnList bootstrap_;
    DsnList applied_;
    std::optional<clients::dns::SvcbResponse> last_response_;
    USERVER_NAMESPACE::utils::PeriodicTask task_;
};

}  // namespace storages::postgres::detail

USERVER_NAMESPACE_END
