#include <storages/postgres/tests/util_pgtest.hpp>

#include <ares_version.h>
#include <libpq-fe.h>
#include <netinet/in.h>
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>

#include <gtest/gtest.h>

#include <userver/clients/dns/resolver.hpp>
#include <userver/engine/single_consumer_event.hpp>
#include <userver/utest/dns_server_mock.hpp>
#include <userver/utest/utest.hpp>

#include <storages/postgres/detail/connection.hpp>
#include <storages/postgres/detail/dsn.hpp>
#include <storages/postgres/detail/svcb_discovery.hpp>
#include <storages/postgres/postgres_config.hpp>
#include <userver/dynamic_config/test_helpers.hpp>
#include <userver/storages/postgres/cluster.hpp>
#include <userver/storages/postgres/dsn.hpp>
#include <userver/storages/postgres/exceptions.hpp>
#include <userver/storages/postgres/statistics.hpp>
#include <userver/storages/postgres/utest/cluster_local.hpp>
#include <userver/utils/statistics/metrics_storage.hpp>
#include <userver/utils/text_light.hpp>
#include <userver/utils/trx_tracker.hpp>

USERVER_NAMESPACE_BEGIN

namespace pg = storages::postgres;

namespace {

struct IdAndValue final {
    int id{};
    std::string value;

    bool operator==(const IdAndValue& other) const { return std::tie(id, value) == std::tie(other.id, other.value); }
};

enum class CheckTxnType { kRw, kRo };

void CheckTransaction(pg::Transaction trx, CheckTxnType txn_type) {
    pg::ResultSet res{nullptr};

    // TODO Check idle connection count before and after begin
    UEXPECT_NO_THROW(res = trx.Execute("SELECT current_setting('transaction_read_only')::bool"));
    EXPECT_FALSE(res.IsEmpty()) << "Result set is obtained";
    EXPECT_EQ(txn_type == CheckTxnType::kRo, res.AsSingleRow<bool>());
    // TODO Check idle connection count before and after commit
    UEXPECT_NO_THROW(trx.Commit());
    UEXPECT_THROW(trx.Commit(), pg::NotInTransaction);
    UEXPECT_NO_THROW(trx.Rollback());
}

void CheckRoTransaction(pg::Transaction trx) { CheckTransaction(std::move(trx), CheckTxnType::kRo); }

void CheckRwTransaction(pg::Transaction trx) { CheckTransaction(std::move(trx), CheckTxnType::kRw); }

pg::Cluster CreateCluster(
    const pg::DsnList& dsns,
    engine::TaskProcessor& bg_task_processor,
    size_t max_size,
    testsuite::TestsuiteTasks& testsuite_tasks,
    pg::ConnectionSettings conn_settings = kCachePreparedStatements,
    clients::dns::Resolver* resolver = nullptr,
    std::shared_ptr<pg::detail::DsnAddressHints> address_hints = {}
) {
    auto source = dynamic_config::GetDefaultSource();
    auto settings = pg::utest::MakeDefaultClusterSettings();
    settings.pool_settings = {0, max_size, max_size};
    settings.conn_settings = conn_settings;
    return pg::Cluster(
        dsns,
        resolver,
        bg_task_processor,
        settings,
        {kTestCmdCtl, {}, {}},
        {},
        {},
        testsuite_tasks,
        source,
        std::make_shared<utils::statistics::MetricsStorage>(),
        0,
        std::move(address_hints)
    );
}

}  // namespace

class PostgreCluster : public PostgreSQLBase {};

#if ARES_VERSION >= 0x011c00
class PostgreSvcbCluster : public PostgreSQLBase {
protected:
    enum class AddressSource { kAdditional, kHints, kNamesOnly };

    clients::dns::AddrVector ResolveBackend(const pg::Dsn& dsn, clients::dns::Resolver& resolver) {
        const auto resolved = pg::ResolveDsnHostaddrs(dsn, resolver, MakeDeadline());
        char* error = nullptr;
        const std::unique_ptr<PQconninfoOption, decltype(&PQconninfoFree)>
            options{PQconninfoParse(resolved.GetUnderlying().c_str(), &error), &PQconninfoFree};
        const std::unique_ptr<char, decltype(&PQfreemem)> error_holder{error, &PQfreemem};
        if (!options) {
            throw std::runtime_error{"Cannot parse the PostgreSQL test DSN"};
        }
        clients::dns::AddrVector result;
        for (auto* opt = options.get(); opt->keyword; ++opt) {
            if (std::string_view{opt->keyword} == "hostaddr" && opt->val) {
                for (const auto& address : utils::text::Split(opt->val, ",")) {
                    result.push_back(engine::io::Sockaddr::MakeIPSocketAddress(address));
                }
            }
        }
        return result;
    }

    void CheckDiscovery(AddressSource source) {
        using Mock = utest::DnsServerMock;
        auto backends = GetDsnListFromEnv();
        if (backends.size() == 1) {
            backends.push_back(backends.front());
        }
        Mock::DnsAnswerVector answers;
        clients::dns::Resolver bootstrap_resolver{GetTaskProcessor(), ::userver::static_config::DnsClient{}};
        std::map<std::string, clients::dns::AddrVector> targets;
        for (std::size_t i = 0; i < backends.size(); ++i) {
            const auto target = "node-" + std::to_string(i) + ".svcb.test";
            const auto host = pg::OptionsFromDsn(backends[i]).host;
            if (host.starts_with('/') || host.starts_with('@')) {
                GTEST_SKIP() << "SVCB DNS tests require a TCP PostgreSQL test DSN";
            }
            const auto addresses = ResolveBackend(backends[i], bootstrap_resolver);
            if (addresses.empty()) {
                GTEST_SKIP() << "The PostgreSQL test DSN has no TCP addresses";
            }
            targets.emplace(target, addresses);
            const auto port_string = pg::OptionsFromDsn(backends[i]).port;
            const auto port = static_cast<std::uint16_t>(port_string.empty() ? 5432 : std::stoi(port_string));
            clients::dns::SvcbRecord record{static_cast<std::uint16_t>(i == 1 ? 1 : 2), target, {}};
            record.params[3] = {static_cast<char>(port >> 8), static_cast<char>(port)};
            for (const auto& address : addresses) {
                const auto ipv4 = address.Domain() == engine::io::AddrDomain::kInet;
                if (source == AddressSource::kHints) {
                    if (ipv4) {
                        const auto& raw = address.As<sockaddr_in>()->sin_addr;
                        record.params[4].append(reinterpret_cast<const char*>(&raw), sizeof(raw));
                    } else {
                        const auto& raw = address.As<sockaddr_in6>()->sin6_addr;
                        record.params[6].append(reinterpret_cast<const char*>(&raw), sizeof(raw));
                    }
                }
                if (source == AddressSource::kAdditional) {
                    answers.push_back(
                        {ipv4 ? Mock::RecordType::kA : Mock::RecordType::kAAAA,
                         address,
                         60,
                         target,
                         Mock::DnsAnswer::Section::kAdditional}
                    );
                }
            }
            answers.push_back(Mock::MakeSvcbAnswer(record, 60));
        }
        engine::SingleConsumerEvent address_query;
        std::atomic<bool> addresses_ready{source == AddressSource::kNamesOnly};
        Mock mock{[&](const Mock::DnsQuery& query) -> Mock::DnsAnswerVector {
            if (query.type == Mock::RecordType::kSvcb) {
                return answers;
            }
            address_query.Send();
            if (!addresses_ready) {
                throw std::runtime_error{"Address queries are unavailable"};
            }
            Mock::DnsAnswerVector result;
            for (const auto& address : targets.at(query.name)) {
                const auto type =
                    address.Domain() == engine::io::AddrDomain::kInet ? Mock::RecordType::kA : Mock::RecordType::kAAAA;
                if (query.type == type) {
                    result.push_back({type, address, 60});
                }
            }
            return result;
        }};
        ::userver::static_config::DnsClient config;
        config.hosts_file_path = "/dev/null";
        config.network_custom_servers = {mock.GetServerAddress()};
        config.network_attempts = 1;
        clients::dns::Resolver resolver{GetTaskProcessor(), config};
        pg::DsnList discovered;
        pg::Cluster* running_cluster = nullptr;
        int updates = 0;
        pg::detail::SvcbDiscovery
            discovery{"_postgresql.svcb.test", backends, resolver, [&](const pg::DsnList& dsns) {
                          discovered = dsns;
                          ++updates;
                          if (running_cluster) {
                              running_cluster->SetDsnList(dsns);
                          }
                      }};
        discovery.Refresh();
        testsuite::TestsuiteTasks testsuite_tasks{true};
        auto cluster = CreateCluster(
            discovered,
            GetTaskProcessor(),
            1,
            testsuite_tasks,
            kCachePreparedStatements,
            &resolver,
            discovery.GetAddressHints()
        );
        running_cluster = &cluster;

        const auto result = cluster.Execute(pg::ClusterHostType::kMaster, "SELECT pg_is_in_recovery()");

        EXPECT_FALSE(result.AsSingleRow<bool>());
        EXPECT_EQ(pg::OptionsFromDsn(discovered.front()).host, "node-0.svcb.test");
        EXPECT_TRUE(address_query.WaitForEventFor(utest::kMaxTestWaitTime));

        // A single test server has two DNS aliases. Round-robin can use both one-connection pools.
        const auto backend_pids = [&] {
            std::set<int> pids;
            for (std::size_t i = 0; i < discovered.size(); ++i) {
                pids.insert(cluster.Execute(pg::ClusterHostType::kMaster, "SELECT pg_backend_pid()")
                                .AsSingleRow<int>());
            }
            return pids;
        };
        const auto before = backend_pids();
        addresses_ready = true;
        resolver.FlushNetworkCache();
        for (const auto& [target, addresses] : targets) {
            static_cast<void>(addresses);
            resolver.Resolve(target, MakeDeadline());
        }
        discovery.Refresh();

        EXPECT_EQ(updates, 1);
        EXPECT_EQ(backend_pids(), before);
    }
};

UTEST_F(PostgreSvcbCluster, ConnectUsingAdditionalWhenAddressQueriesFail) {
    CheckDiscovery(AddressSource::kAdditional);
}

UTEST_F(PostgreSvcbCluster, ConnectUsingHintsWhenAddressQueriesFail) { CheckDiscovery(AddressSource::kHints); }

UTEST_F(PostgreSvcbCluster, ConnectUsingNormalResolutionWhenAddressesAreMissing) {
    CheckDiscovery(AddressSource::kNamesOnly);
}

UTEST_F(PostgreSvcbCluster, ServiceDsnFollowsMembershipChanges) {
    using Mock = utest::DnsServerMock;
    const auto backend = GetDsnFromEnv();
    const auto options = pg::OptionsFromDsn(backend);
    if (options.host.starts_with('/') || options.host.starts_with('@')) {
        GTEST_SKIP() << "SVCB DNS tests require a TCP PostgreSQL test DSN";
    }
    clients::dns::Resolver bootstrap_resolver{GetTaskProcessor(), ::userver::static_config::DnsClient{}};
    const auto addresses = ResolveBackend(backend, bootstrap_resolver);
    ASSERT_FALSE(addresses.empty());
    // pg2 is unavailable. Once pg1 leaves the RRset only pg3 can serve a query.
    const auto first = Mock::MakeSvcbAnswer({1, "pg1.cluster.test", {}}, 0);
    const auto second = Mock::MakeSvcbAnswer({2, "pg2.cluster.test", {}}, 0);
    const auto third = Mock::MakeSvcbAnswer({2, "pg3.cluster.test", {}}, 0);
    Mock::DnsAnswerVector members{first, second};
    Mock mock{[&](const Mock::DnsQuery& query) -> Mock::DnsAnswerVector {
        if (query.type == Mock::RecordType::kSvcb) {
            return members;
        }
        if (query.name != "pg1.cluster.test" && query.name != "pg3.cluster.test") {
            return {};
        }
        Mock::DnsAnswerVector result;
        for (const auto& address : addresses) {
            const auto type =
                address.Domain() == engine::io::AddrDomain::kInet ? Mock::RecordType::kA : Mock::RecordType::kAAAA;
            if (query.type == type) {
                result.push_back({type, address, 60});
            }
        }
        return result;
    }};
    ::userver::static_config::DnsClient config;
    config.hosts_file_path = "/dev/null";
    config.network_custom_servers = {mock.GetServerAddress()};
    clients::dns::Resolver resolver{GetTaskProcessor(), config};
    const auto port = options.port.empty() ? "5432" : options.port;
    const auto service = pg::detail::WithEndpoint(backend, "cluster.test", port);
    pg::DsnList active;
    pg::detail::SvcbDiscovery
        discovery{std::nullopt, {service}, resolver, [&](const pg::DsnList& dsns) { active = dsns; }};
    active = discovery.Prepare();
    ASSERT_EQ(active.size(), 2);
    testsuite::TestsuiteTasks tasks{true};
    auto cluster = CreateCluster(
        active,
        GetTaskProcessor(),
        1,
        tasks,
        kCachePreparedStatements,
        &resolver,
        discovery.GetAddressHints()
    );
    EXPECT_EQ(cluster.GetStatistics()->master.host_port, "pg1.cluster.test:" + port);

    members.push_back(third);
    discovery.Refresh();
    ASSERT_EQ(active.size(), 3);
    cluster.SetDsnList(active);
    members = {second, third};
    discovery.Refresh();
    ASSERT_EQ(active.size(), 2);
    cluster.SetDsnList(active);
    EXPECT_EQ(cluster.GetStatistics()->master.host_port, "pg3.cluster.test:" + port);
    EXPECT_EQ(cluster.Execute(pg::ClusterHostType::kMaster, "SELECT 1").AsSingleRow<int>(), 1);
}
#endif

UTEST_F(PostgreCluster, ClusterEmptyPool) {
    testsuite::TestsuiteTasks testsuite_tasks{true};
    auto cluster = CreateCluster(GetDsnListFromEnv(), GetTaskProcessor(), 0, testsuite_tasks);

    UEXPECT_THROW(cluster.Begin({}), pg::PoolError);
}

UTEST_F(PostgreCluster, PartiallyUnavailable) {
    testsuite::TestsuiteTasks testsuite_tasks{true};
    auto dsns = GetDsnListFromEnv();
    dsns.push_back(GetUnavailableDsn());

    auto cluster = CreateCluster(dsns, GetTaskProcessor(), 1, testsuite_tasks);

    CheckRwTransaction(cluster.Begin(pg::Transaction::RW));
    CheckRoTransaction(cluster.Begin(pg::Transaction::RO));
}

UTEST_F(PostgreCluster, ClusterSlaveRW) {
    testsuite::TestsuiteTasks testsuite_tasks{true};
    auto cluster = CreateCluster(GetDsnListFromEnv(), GetTaskProcessor(), 1, testsuite_tasks);

    UEXPECT_THROW(cluster.Begin(pg::ClusterHostType::kSlave, {}), pg::ClusterUnavailable);
    UEXPECT_THROW(cluster.Begin(pg::ClusterHostType::kSlave, pg::Transaction::RW), pg::ClusterUnavailable);
    UEXPECT_THROW(
        cluster.Begin({pg::ClusterHostType::kSlave, pg::ClusterHostType::kRoundRobin}, {}),
        pg::ClusterUnavailable
    );
    UEXPECT_THROW(
        cluster.Begin({pg::ClusterHostType::kSlave, pg::ClusterHostType::kRoundRobin}, pg::Transaction::RW),
        pg::ClusterUnavailable
    );
    UEXPECT_THROW(
        cluster.Begin({pg::ClusterHostType::kSlave, pg::ClusterHostType::kNearest}, {}),
        pg::ClusterUnavailable
    );
    UEXPECT_THROW(
        cluster.Begin({pg::ClusterHostType::kSlave, pg::ClusterHostType::kNearest}, pg::Transaction::RW),
        pg::ClusterUnavailable
    );
}

UTEST_F(PostgreCluster, ClusterSyncSlaveRW) {
    testsuite::TestsuiteTasks testsuite_tasks{true};
    auto cluster = CreateCluster(GetDsnListFromEnv(), GetTaskProcessor(), 1, testsuite_tasks);

    UEXPECT_THROW(cluster.Begin(pg::ClusterHostType::kSyncSlave, {}), pg::ClusterUnavailable);
    UEXPECT_THROW(cluster.Begin(pg::ClusterHostType::kSyncSlave, pg::Transaction::RW), pg::ClusterUnavailable);
}

UTEST_F(PostgreCluster, ClusterMasterRW) {
    testsuite::TestsuiteTasks testsuite_tasks{true};
    auto cluster = CreateCluster(GetDsnListFromEnv(), GetTaskProcessor(), 1, testsuite_tasks);

    CheckRwTransaction(cluster.Begin({}));
    CheckRwTransaction(cluster.Begin(pg::Transaction::RW));
    CheckRwTransaction(cluster.Begin(pg::ClusterHostType::kMaster, {}));
    CheckRwTransaction(cluster.Begin(pg::ClusterHostType::kMaster, pg::Transaction::RW));
}

UTEST_F(PostgreCluster, ClusterAnyRW) {
    testsuite::TestsuiteTasks testsuite_tasks{true};
    auto cluster = CreateCluster(GetDsnListFromEnv(), GetTaskProcessor(), 1, testsuite_tasks);

    CheckRwTransaction(cluster.Begin({pg::ClusterHostType::kMaster, pg::ClusterHostType::kSlave}, {}));
    CheckRwTransaction(cluster.Begin({pg::ClusterHostType::kMaster, pg::ClusterHostType::kSlave}, pg::Transaction::RW));
    CheckRwTransaction(
        cluster.Begin({pg::ClusterHostType::kMaster, pg::ClusterHostType::kSlave, pg::ClusterHostType::kRoundRobin}, {})
    );
    CheckRwTransaction(cluster.Begin(
        {pg::ClusterHostType::kMaster, pg::ClusterHostType::kSlave, pg::ClusterHostType::kRoundRobin},
        pg::Transaction::RW
    ));
    CheckRwTransaction(
        cluster.Begin({pg::ClusterHostType::kMaster, pg::ClusterHostType::kSlave, pg::ClusterHostType::kNearest}, {})
    );
    CheckRwTransaction(cluster.Begin(
        {pg::ClusterHostType::kMaster, pg::ClusterHostType::kSlave, pg::ClusterHostType::kNearest},
        pg::Transaction::RW
    ));

    UEXPECT_THROW(
        cluster.Begin(
            {pg::ClusterHostType::kMaster,
             pg::ClusterHostType::kSlave,
             pg::ClusterHostType::kRoundRobin,
             pg::ClusterHostType::kNearest},
            {}
        ),
        pg::LogicError
    );
    UEXPECT_THROW(
        cluster.Begin(
            {pg::ClusterHostType::kMaster,
             pg::ClusterHostType::kSlave,
             pg::ClusterHostType::kRoundRobin,
             pg::ClusterHostType::kNearest},
            pg::Transaction::RW
        ),
        pg::LogicError
    );
}

UTEST_F(PostgreCluster, ClusterSlaveRO) {
    testsuite::TestsuiteTasks testsuite_tasks{true};
    auto cluster = CreateCluster(GetDsnListFromEnv(), GetTaskProcessor(), 1, testsuite_tasks);

    CheckRoTransaction(cluster.Begin(pg::Transaction::RO));
    CheckRoTransaction(cluster.Begin(pg::ClusterHostType::kSlave, pg::Transaction::RO));
    CheckRoTransaction(cluster
                           .Begin({pg::ClusterHostType::kSlave, pg::ClusterHostType::kRoundRobin}, pg::Transaction::RO)
    );
    CheckRoTransaction(cluster.Begin({pg::ClusterHostType::kSlave, pg::ClusterHostType::kNearest}, pg::Transaction::RO)
    );

    UEXPECT_THROW(
        cluster.Begin(
            {pg::ClusterHostType::kSlave, pg::ClusterHostType::kRoundRobin, pg::ClusterHostType::kNearest},
            pg::Transaction::RO
        ),
        pg::LogicError
    );
}

UTEST_F(PostgreCluster, ClusterSyncSlaveRO) {
    testsuite::TestsuiteTasks testsuite_tasks{true};
    auto cluster = CreateCluster(GetDsnListFromEnv(), GetTaskProcessor(), 1, testsuite_tasks);

    CheckRoTransaction(cluster.Begin(pg::ClusterHostType::kSyncSlave, pg::Transaction::RO));
}

UTEST_F(PostgreCluster, ClusterMasterRO) {
    testsuite::TestsuiteTasks testsuite_tasks{true};
    auto cluster = CreateCluster(GetDsnListFromEnv(), GetTaskProcessor(), 1, testsuite_tasks);

    CheckRoTransaction(cluster.Begin(pg::ClusterHostType::kMaster, pg::Transaction::RO));
}

UTEST_F(PostgreCluster, ClusterAnyRO) {
    testsuite::TestsuiteTasks testsuite_tasks{true};
    auto cluster = CreateCluster(GetDsnListFromEnv(), GetTaskProcessor(), 1, testsuite_tasks);

    CheckRoTransaction(cluster.Begin({pg::ClusterHostType::kSlave, pg::ClusterHostType::kMaster}, pg::Transaction::RO));
    CheckRoTransaction(cluster.Begin(
        {pg::ClusterHostType::kSlave, pg::ClusterHostType::kMaster, pg::ClusterHostType::kRoundRobin},
        pg::Transaction::RO
    ));
    CheckRoTransaction(cluster.Begin(
        {pg::ClusterHostType::kSlave, pg::ClusterHostType::kMaster, pg::ClusterHostType::kNearest},
        pg::Transaction::RO
    ));

    UEXPECT_THROW(
        cluster.Begin(
            {pg::ClusterHostType::kSlave,
             pg::ClusterHostType::kMaster,
             pg::ClusterHostType::kRoundRobin,
             pg::ClusterHostType::kNearest},
            pg::Transaction::RO
        ),
        pg::LogicError
    );
}

UTEST_F(PostgreCluster, SingleQuery) {
    testsuite::TestsuiteTasks testsuite_tasks{true};
    auto cluster = CreateCluster(GetDsnListFromEnv(), GetTaskProcessor(), 1, testsuite_tasks);

    UEXPECT_THROW(cluster.Execute({}, "select 1"), pg::LogicError);

    pg::ResultSet res{nullptr};
    UEXPECT_NO_THROW(res = cluster.Execute(pg::ClusterHostType::kMaster, "select 1"));
    EXPECT_EQ(1, res.Size());
    UEXPECT_NO_THROW(res = cluster.Execute(pg::ClusterHostType::kSyncSlave, "select 1"));
    EXPECT_EQ(1, res.Size());
    UEXPECT_NO_THROW(res = cluster.Execute(pg::ClusterHostType::kSlave, "select 1"));
    EXPECT_EQ(1, res.Size());
    UEXPECT_NO_THROW(res = cluster.Execute({pg::ClusterHostType::kMaster, pg::ClusterHostType::kSlave}, "select 1"));
    EXPECT_EQ(1, res.Size());
}

UTEST_F(PostgreCluster, HostSelectionSingleQuery) {
    testsuite::TestsuiteTasks testsuite_tasks{true};
    auto cluster = CreateCluster(GetDsnListFromEnv(), GetTaskProcessor(), 1, testsuite_tasks);

    UEXPECT_THROW(cluster.Execute({pg::ClusterHostType::kRoundRobin}, "select 1"), pg::LogicError);
    UEXPECT_THROW(cluster.Execute({pg::ClusterHostType::kNearest}, "select 1"), pg::LogicError);
    UEXPECT_THROW(
        cluster.Execute({pg::ClusterHostType::kNearest, pg::ClusterHostType::kRoundRobin}, "select 1"),
        pg::LogicError
    );

    pg::ResultSet res{nullptr};
    UEXPECT_NO_THROW(
        res = cluster.Execute({pg::ClusterHostType::kSlave, pg::ClusterHostType::kRoundRobin}, "select 1")
    );
    EXPECT_EQ(1, res.Size());
    UEXPECT_NO_THROW(res = cluster.Execute({pg::ClusterHostType::kSlave, pg::ClusterHostType::kNearest}, "select 1"));
    EXPECT_EQ(1, res.Size());
    UEXPECT_NO_THROW(
        res = cluster.Execute(
            {pg::ClusterHostType::kSlave, pg::ClusterHostType::kMaster, pg::ClusterHostType::kRoundRobin},
            "select 1"
        )
    );
    EXPECT_EQ(1, res.Size());
    UEXPECT_NO_THROW(
        res = cluster.Execute(
            {pg::ClusterHostType::kSlave, pg::ClusterHostType::kMaster, pg::ClusterHostType::kNearest},
            "select 1"
        )
    );
    EXPECT_EQ(1, res.Size());

    UEXPECT_THROW(
        cluster.Execute(
            {pg::ClusterHostType::kSlave, pg::ClusterHostType::kRoundRobin, pg::ClusterHostType::kNearest},
            "select 1"
        ),
        pg::LogicError
    );
    UEXPECT_THROW(
        cluster.Execute(
            {pg::ClusterHostType::kSlave,
             pg::ClusterHostType::kMaster,
             pg::ClusterHostType::kRoundRobin,
             pg::ClusterHostType::kNearest},
            "select 1"
        ),
        pg::LogicError
    );
}

UTEST_F(PostgreCluster, TransactionTimeouts) {
    testsuite::TestsuiteTasks testsuite_tasks{true};
    auto cluster = CreateCluster(GetDsnListFromEnv(), GetTaskProcessor(), 1, testsuite_tasks);

    {
        // Default transaction no timeout
        auto trx = cluster.Begin(pg::Transaction::RW);
        UEXPECT_NO_THROW(trx.Execute("select pg_sleep(0.1)"));
        trx.Rollback();
    }
    {
        // Default transaction timeout
        auto trx = cluster.Begin(pg::Transaction::RW);
        UEXPECT_THROW(trx.Execute("select pg_sleep(10)"), pg::QueryCancelled);
        trx.Rollback();
    }
    {
        // Custom transaction no timeout
        auto trx = cluster.Begin(pg::Transaction::RW, kTestCmdCtl.WithStatementTimeout(std::chrono::milliseconds{250}));
        UEXPECT_NO_THROW(trx.Execute("select pg_sleep(0.1)"));
        trx.Commit();
    }
    {
        // Custom transaction timeout
        auto trx = cluster.Begin(pg::Transaction::RW, kTestCmdCtl.WithStatementTimeout(std::chrono::milliseconds{50}));
        UEXPECT_THROW(trx.Execute("select pg_sleep(0.1)"), pg::QueryCancelled);
        UEXPECT_THROW(trx.Commit(), pg::RuntimeError);
    }
    {
        static const std::string kTestTransactionName = "test-transaction-name";
        const pg::CommandControlByQueryMap ccq_map{
            {kTestTransactionName, kTestCmdCtl.WithStatementTimeout(std::chrono::milliseconds{50})}
        };
        cluster.SetQueriesCommandControl(ccq_map);
        // Use timeout for custom transaction name
        auto trx = cluster.Begin(kTestTransactionName, pg::Transaction::RW);
        UEXPECT_THROW(trx.Execute("select pg_sleep(0.1)"), pg::QueryCancelled);
        UEXPECT_THROW(trx.Commit(), pg::RuntimeError);
    }
}

utils::statistics::Rate GetTriggers() { return utils::trx_tracker::GetStatistics().triggers; }

UTEST_F(PostgreCluster, TransactionTracker) {
    testsuite::TestsuiteTasks testsuite_tasks{true};
    auto cluster = CreateCluster(GetDsnListFromEnv(), GetTaskProcessor(), 1, testsuite_tasks);

    const utils::trx_tracker::impl::GlobalEnabler enabler;

    {
        // Commit
        utils::trx_tracker::ResetStatistics();
        auto trx = cluster.Begin(pg::Transaction::RW);
        utils::trx_tracker::CheckNoTransactions();
        trx.Commit();
        utils::trx_tracker::CheckNoTransactions();
        EXPECT_EQ(GetTriggers(), 1);
    }
    {
        // Rollback
        utils::trx_tracker::ResetStatistics();
        auto trx = cluster.Begin(pg::Transaction::RW);
        utils::trx_tracker::CheckNoTransactions();
        trx.Rollback();
        utils::trx_tracker::CheckNoTransactions();
        EXPECT_EQ(GetTriggers(), 1);
    }
    {
        // Rollback on destruction
        utils::trx_tracker::ResetStatistics();
        {
            auto trx = cluster.Begin(pg::Transaction::RW);
            utils::trx_tracker::CheckNoTransactions();
        }
        utils::trx_tracker::CheckNoTransactions();
        EXPECT_EQ(GetTriggers(), 1);
    }
    {
        // Trx with empty ConnectionPtr
        utils::trx_tracker::ResetStatistics();

        {
            auto empty_trx = storages::postgres::Transaction(storages::postgres::detail::ConnectionPtr(nullptr));
            utils::trx_tracker::CheckNoTransactions();
        }

        utils::trx_tracker::ResetStatistics();
        auto trx = cluster.Begin(pg::Transaction::RW);
        utils::trx_tracker::CheckNoTransactions();
        trx.Commit();
        utils::trx_tracker::CheckNoTransactions();
        EXPECT_EQ(GetTriggers(), 1);
    }
}

UTEST_F(PostgreCluster, NonTransactionExecuteWithParameterStore) {
    testsuite::TestsuiteTasks testsuite_tasks{true};
    auto cluster = CreateCluster(GetDsnListFromEnv(), GetTaskProcessor(), 1, testsuite_tasks);

    {
        auto res = cluster.Execute(pg::ClusterHostType::kMaster, "select $1", pg::ParameterStore{}.PushBack(1));
        EXPECT_EQ(1, res.Size());
    }
    {
        pg::CommandControl cc{std::chrono::milliseconds{50}, std::chrono::milliseconds{300}};
        auto res = cluster.Execute(pg::ClusterHostType::kMaster, cc, "select $1", pg::ParameterStore{}.PushBack(1));
        EXPECT_EQ(1, res.Size());
    }
}

UTEST_F(PostgreCluster, NonTransactionExecuteNamedQueryWithParameterStore) {
    testsuite::TestsuiteTasks testsuite_tasks{true};
    auto cluster = CreateCluster(GetDsnListFromEnv(), GetTaskProcessor(), 1, testsuite_tasks);

    const std::string statement_name = "parameter_store_named_query";
    const pg::Query query{"select $1", pg::Query::Name{statement_name}};

    auto res = cluster.Execute(pg::ClusterHostType::kMaster, query, pg::ParameterStore{}.PushBack(1));
    EXPECT_EQ(1, res.Size());

    // Named queries are prepared as q_<id>_<name>. If ParameterStore path drops
    // Query::Name, the prepared statement will not contain the query name.
    auto prepared = cluster.Execute(
        pg::ClusterHostType::kMaster,
        "SELECT COUNT(name) FROM pg_prepared_statements WHERE name LIKE $1",
        "%_" + statement_name
    );
    EXPECT_GE(prepared.AsSingleRow<int>(), 1);
}

UTEST_F(PostgreCluster, NonTransactionExecuteWithParameterStoreMove) {
    testsuite::TestsuiteTasks testsuite_tasks{true};
    auto cluster = CreateCluster(GetDsnListFromEnv(), GetTaskProcessor(), 1, testsuite_tasks);

    {
        pg::ParameterStore store{};
        store.PushBack(1);
        auto store_moved = std::move(store);
        auto res = cluster.Execute(pg::ClusterHostType::kMaster, "select $1", store_moved);
        EXPECT_EQ(1, res.Size());
    }
    {
        pg::CommandControl cc{std::chrono::milliseconds{50}, std::chrono::milliseconds{300}};
        pg::ParameterStore store{};
        store.PushBack(1);
        auto store_moved = std::move(store);
        auto res = cluster.Execute(pg::ClusterHostType::kMaster, cc, "select $1", store_moved);
        EXPECT_EQ(1, res.Size());
    }
}

UTEST_F(PostgreCluster, NonTransactionExecuteSameNameDifferentQueriesWithParameterStore) {
    testsuite::TestsuiteTasks testsuite_tasks{true};
    auto cluster = CreateCluster(GetDsnListFromEnv(), GetTaskProcessor(), 1, testsuite_tasks);

    // Same Query::Name with different SQL must keep distinct prepared statements
    // (id is derived from statement text, not from the shared name).
    const pg::Query::Name query_name{"parameter_store_same_name"};
    const pg::Query select_arg{"select $1", query_name};
    const pg::Query select_arg_plus_ten{"select $1 + 10", query_name};

    auto res1 = cluster.Execute(pg::ClusterHostType::kMaster, select_arg, pg::ParameterStore{}.PushBack(1));
    EXPECT_EQ(1, res1.AsSingleRow<int>());

    auto res2 = cluster.Execute(pg::ClusterHostType::kMaster, select_arg_plus_ten, pg::ParameterStore{}.PushBack(1));
    EXPECT_EQ(11, res2.AsSingleRow<int>());

    // Interleave again to ensure caches are not confused by the shared name.
    EXPECT_EQ(
        2,
        cluster.Execute(pg::ClusterHostType::kMaster, select_arg, pg::ParameterStore{}.PushBack(2)).AsSingleRow<int>()
    );
    EXPECT_EQ(
        12,
        cluster.Execute(pg::ClusterHostType::kMaster, select_arg_plus_ten, pg::ParameterStore{}.PushBack(2))
            .AsSingleRow<int>()
    );

    auto prepared = cluster.Execute(
        pg::ClusterHostType::kMaster,
        "SELECT COUNT(name) FROM pg_prepared_statements WHERE name LIKE $1",
        "%_" + query_name.GetUnderlying()
    );
    EXPECT_GE(prepared.AsSingleRow<int>(), 2);
}

UTEST_F(PostgreCluster, ListenNotify) {
    constexpr auto kListenChannel = std::string_view{"foo"};
    constexpr auto kNotifyPayload = std::string_view{"bar"};
    static const auto kNotifyDeadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);

    testsuite::TestsuiteTasks testsuite_tasks{true};
    auto cluster = CreateCluster(GetDsnListFromEnv(), GetTaskProcessor(), 2, testsuite_tasks);

    auto scope = cluster.Listen(kListenChannel);

    UEXPECT_NO_THROW(cluster.Execute(pg::ClusterHostType::kMaster, "select pg_notify($1, NULL)", kListenChannel));
    UEXPECT_NO_THROW(
        cluster.Execute(pg::ClusterHostType::kMaster, "select pg_notify($1, $2)", kListenChannel, kNotifyPayload)
    );

    auto ntf = scope.WaitNotify(kNotifyDeadline);
    EXPECT_EQ(ntf.channel, kListenChannel);
    EXPECT_FALSE(ntf.payload);

    ntf = scope.WaitNotify(kNotifyDeadline);
    EXPECT_EQ(ntf.channel, kListenChannel);
    EXPECT_TRUE(ntf.payload && *ntf.payload == kNotifyPayload);

    UEXPECT_THROW(
        scope.WaitNotify(engine::Deadline::FromDuration(std::chrono::milliseconds{50})),
        pg::ConnectionTimeoutError
    );
}

UTEST_F(PostgreCluster, DecomposeSingleQuery) {
    testsuite::TestsuiteTasks testsuite_tasks{true};
    auto cluster = CreateCluster(GetDsnListFromEnv(), GetTaskProcessor(), 1, testsuite_tasks);

    const auto rows = std::vector<IdAndValue>{{1, "foo"}, {2, "bar"}};

    pg::ResultSet res{nullptr};
    UEXPECT_NO_THROW(
        res = cluster.ExecuteDecompose(pg::ClusterHostType::kMaster, "select * from unnest($1, $2)", rows)
    );

    EXPECT_EQ(rows, res.AsContainer<std::vector<IdAndValue>>(pg::kRowTag));
}

USERVER_NAMESPACE_END
