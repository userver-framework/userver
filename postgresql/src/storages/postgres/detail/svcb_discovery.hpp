#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <storages/postgres/detail/dsn.hpp>
#include <userver/clients/dns/resolver_fwd.hpp>
#include <userver/clients/dns/svcb.hpp>
#include <userver/engine/mutex.hpp>
#include <userver/storages/postgres/dsn.hpp>
#include <userver/utils/periodic_task.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::postgres::detail {

// Experimental PostgreSQL binding: all compatible ServiceMode records describe
// cluster membership; priority is not used for role selection or ordering.
DsnList MakeSvcbDsnList(
    const Dsn& bootstrap,
    const clients::dns::SvcbResponse& response,
    const std::vector<std::string>& target_suffixes = {},
    DsnAddressHints::Entries* address_hints = nullptr,
    std::chrono::steady_clock::time_point received_at = std::chrono::steady_clock::now()
);

class SvcbDiscovery final {
public:
    using Apply = std::function<void(const DsnList&)>;

    SvcbDiscovery(
        std::string owner,
        DsnList bootstrap,
        clients::dns::Resolver& resolver,
        Apply apply,
        std::vector<std::string> target_suffixes = {}
    );
    ~SvcbDiscovery();

    // Bind the constructed cluster before starting its background refreshes.
    void Start(std::string task_name, Apply apply = {});

    // Called before constructing Cluster; does not invoke its apply callback.
    DsnList Prepare();

    std::shared_ptr<DsnAddressHints> GetAddressHints() const;

    void UpdateBootstrap(DsnList bootstrap);

    // Performs one bounded lookup. Errors leave the last successfully applied
    // membership unchanged. Also used before starting the background task.
    std::chrono::milliseconds Refresh();

private:
    friend struct SvcbDiscoveryTestPeer;

    enum class Phase {
        kPrepare,  ///< Resolve initial membership before Cluster exists.
        kRunning,  ///< Apply membership changes to the running Cluster.
    };

    std::chrono::milliseconds Refresh(Phase phase);

    // Requires mutex_.
    std::chrono::milliseconds GetRefreshPeriod() const;

    const std::string owner_;
    std::vector<std::string> target_suffixes_;
    clients::dns::Resolver& resolver_;
    Apply apply_;
    engine::Mutex mutex_;
    DsnList bootstrap_;
    DsnList applied_;
    std::optional<clients::dns::SvcbResponse> last_response_;
    std::chrono::steady_clock::time_point last_response_time_{};
    const std::shared_ptr<DsnAddressHints> address_hints_{std::make_shared<DsnAddressHints>()};
    bool prepared_{false};
    USERVER_NAMESPACE::utils::PeriodicTask task_;
};

}  // namespace storages::postgres::detail

USERVER_NAMESPACE_END
