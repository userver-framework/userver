#include <ares_version.h>
#include <libpq-fe.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

#include <gtest/gtest.h>

#include <storages/postgres/detail/dsn.hpp>
#include <storages/postgres/detail/svcb_discovery.hpp>
#include <userver/clients/dns/resolver.hpp>
#include <userver/engine/async.hpp>
#include <userver/formats/yaml/serialize.hpp>
#include <userver/storages/postgres/component.hpp>
#include <userver/utest/dns_server_mock.hpp>
#include <userver/utest/utest.hpp>
#include <userver/yaml_config/impl/validate_static_config.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::postgres::detail {

struct SvcbDiscoveryTestPeer {
    static void SetPreviousLongTtl(SvcbDiscovery& discovery) {
        auto settings = discovery.task_.GetCurrentSettings();
        settings.period = std::chrono::hours{1};
        settings.distribution = std::chrono::minutes{15};
        discovery.task_.SetSettings(settings);
    }

    static bool RunStep(SvcbDiscovery& discovery) { return discovery.task_.SynchronizeDebug(); }

    static void Suspend(SvcbDiscovery& discovery) { discovery.task_.SuspendDebug(); }

    static auto Settings(const SvcbDiscovery& discovery) { return discovery.task_.GetCurrentSettings(); }
};

}  // namespace storages::postgres::detail

namespace {

namespace pg = storages::postgres;
using Record = clients::dns::SvcbRecord;
using Response = clients::dns::SvcbResponse;
using Mock = utest::DnsServerMock;

const pg::Dsn kBootstrap{"host=bootstrap.example port=5433 dbname=app user=alice password=secret"};

pg::DsnList Bootstrap(const pg::Dsn& first = kBootstrap) {
    return {first, pg::detail::WithEndpoint(first, "standby-bootstrap.example", "5433")};
}

Response Membership() {
    return {
        {{2, "replica.example", {}}, {1, "primary.example", {{3, std::string{"\x19\x20", 2}}}}},
        std::chrono::seconds{30}
    };
}

std::map<std::string, std::string> ReadOptions(const pg::Dsn& dsn) {
    char* error = nullptr;
    const std::unique_ptr<PQconninfoOption, decltype(&PQconninfoFree)>
        options{PQconninfoParse(dsn.GetUnderlying().c_str(), &error), &PQconninfoFree};
    const std::unique_ptr<char, decltype(&PQfreemem)> error_holder{error, &PQfreemem};
    if (!options) {
        throw std::runtime_error{"Cannot parse the rebuilt DSN"};
    }
    std::map<std::string, std::string> result;
    for (auto* opt = options.get(); opt->keyword; ++opt) {
        if (opt->val) {
            result.emplace(opt->keyword, opt->val);
        }
    }
    return result;
}

TEST(PostgresSvcb, CanonicalMembershipKeepsAllReplicas) {
    auto response = Membership();
    response.records.push_back({2, "cascade.example", {{65280, "optional metadata"}}});

    const auto dsns = pg::detail::MakeSvcbDsnList(kBootstrap, response);

    ASSERT_EQ(dsns.size(), 3);
    EXPECT_EQ(pg::GetHostPort(dsns[0]), "cascade.example:5433");
    EXPECT_EQ(pg::GetHostPort(dsns[1]), "primary.example:6432");
    EXPECT_EQ(pg::GetHostPort(dsns[2]), "replica.example:5433");
}

TEST(PostgresSvcb, AnswerOrderAndOptionalMetadataDoNotChangeDsns) {
    auto response = Membership();
    const auto before = pg::detail::MakeSvcbDsnList(kBootstrap, response);
    std::reverse(response.records.begin(), response.records.end());
    response.records.front().params[65281] = "location hint";
    response.records.push_back({20, "REPLICA.example.", {}});

    EXPECT_EQ(pg::detail::MakeSvcbDsnList(kBootstrap, response), before);
}

TEST(PostgresSvcb, PriorityDoesNotAffectTopologyOrder) {
    auto response = Membership();
    const auto before = pg::detail::MakeSvcbDsnList(kBootstrap, response);
    response.records.front().priority = 1;
    response.records.back().priority = 2;

    const auto dsns = pg::detail::MakeSvcbDsnList(kBootstrap, response);

    EXPECT_EQ(dsns, before);
}

TEST(PostgresSvcb, CredentialsAndTlsArePreservedWithoutStaleHostaddr) {
    const pg::Dsn bootstrap{
        "host=bootstrap.example hostaddr=127.0.0.1 user=alice dbname=app "
        "password='quote\\\' and \\\\ slash' sslmode=verify-full sslrootcert='/tmp/root cert.pem'"
    };
    const auto dsns = pg::detail::MakeSvcbDsnList(bootstrap, Membership());
    const auto options = ReadOptions(dsns.front());

    EXPECT_EQ(options.at("host"), "primary.example");
    EXPECT_EQ(options.count("hostaddr"), 0);
    EXPECT_EQ(options.at("user"), "alice");
    EXPECT_EQ(options.at("dbname"), "app");
    EXPECT_EQ(options.at("password"), "quote' and \\ slash");
    EXPECT_EQ(options.at("sslmode"), "verify-full");
    EXPECT_EQ(options.at("sslrootcert"), "/tmp/root cert.pem");
}

class SvcbConnectionOption : public ::testing::TestWithParam<std::string> {};

TEST_P(SvcbConnectionOption, EmptyOrWhitespaceValueIsPreserved) {
    const pg::Dsn bootstrap{"host=bootstrap.example application_name='" + GetParam() + "'"};

    const auto dsns = pg::detail::MakeSvcbDsnList(bootstrap, Membership());

    EXPECT_EQ(ReadOptions(dsns.front()).at("application_name"), GetParam());
    EXPECT_EQ(pg::GetHostPort(dsns.front()), "primary.example:6432");
}

INSTANTIATE_TEST_SUITE_P(PostgresSvcb, SvcbConnectionOption, ::testing::Values("", "\t", "\n"));

class UnsupportedSvcb : public ::testing::TestWithParam<Record> {};

TEST_P(UnsupportedSvcb, DoesNotBecomeACandidate) {
    auto response = Membership();
    response.records.push_back(GetParam());

    EXPECT_EQ(pg::detail::MakeSvcbDsnList(kBootstrap, response), pg::detail::MakeSvcbDsnList(kBootstrap, Membership()));
}

INSTANTIATE_TEST_SUITE_P(
    PostgresSvcb,
    UnsupportedSvcb,
    ::testing::Values(
        Record{2, "other.example", {{0, std::string{"\xff\x00", 2}}, {65280, "unknown mandatory"}}},
        Record{2, "other.example", {{0, std::string{"\x00\x03", 2}}}},
        Record{2, "other.example", {{3, std::string{"\0\0", 2}}}},
        Record{2, "other.example", {{1, std::string{"\x02h2", 3}}}},
        Record{2, "other.example", {{5, "unsupported ech"}}},
        Record{2, "other.example user=mallory", {}},
        Record{2, ".", {}}
    )
);

TEST(PostgresSvcb, MandatoryPortIsSupported) {
    auto response = Membership();
    response.records.back().params[0] = std::string{"\0\3", 2};

    const auto dsns = pg::detail::MakeSvcbDsnList(kBootstrap, response);

    EXPECT_EQ(pg::GetHostPort(dsns.front()), "primary.example:6432");
}

class MalformedSvcb : public ::testing::TestWithParam<Record> {};

TEST_P(MalformedSvcb, RejectsEntireMembership) {
    auto response = Membership();
    response.records.push_back(GetParam());

    EXPECT_THROW(pg::detail::MakeSvcbDsnList(kBootstrap, response), clients::dns::NotResolvedException);
}

INSTANTIATE_TEST_SUITE_P(
    PostgresSvcb,
    MalformedSvcb,
    ::testing::Values(
        Record{2, "other.example", {{0, ""}}},
        Record{2, "other.example", {{0, std::string{"\0\3\0", 3}}}},
        Record{2, "other.example", {{0, std::string{"\0\3\0\3", 4}}, {3, std::string{"\x15\x38", 2}}}},
        Record{2, "other.example", {{3, "bad port"}}},
        Record{2, "other.example", {{0, std::string{"\xff\0", 2}}, {4, "bad"}, {65280, "future"}}},
        Record{2, "other.example", {{1, std::string{"\x05h2", 3}}}}
    )
);

TEST(PostgresSvcb, MandatoryAddressHintsAreSupported) {
    auto response = Membership();
    response.records.back().params[0] = std::string{"\0\4\0\6", 4};
    response.records.back().params[4] = std::string{"\x7f\0\0\1", 4};
    response.records.back().params[6] = std::string(16, '\0');

    const auto dsns = pg::detail::MakeSvcbDsnList(kBootstrap, response);

    EXPECT_EQ(pg::GetHostPort(dsns.front()), "primary.example:6432");
}

TEST(PostgresSvcb, AliasModeRejectsTheRrset) {
    auto response = Membership();
    response.records.push_back({0, "alias.example", {}});

    EXPECT_THROW(pg::detail::MakeSvcbDsnList(kBootstrap, response), clients::dns::NotResolvedException);
}

TEST(PostgresSvcb, SingleCandidateCannotSelectStandaloneMode) {
    auto response = Membership();
    response.records.resize(1);

    EXPECT_THROW(pg::detail::MakeSvcbDsnList(kBootstrap, response), clients::dns::NotResolvedException);
}

#if ARES_VERSION >= 0x011c00
class PostgresSvcbDiscovery : public ::testing::Test {
protected:
    PostgresSvcbDiscovery()
        : mock_([this](const Mock::DnsQuery& query) -> Mock::DnsAnswerVector {
              if (fail_) {
                  throw std::runtime_error{"SERVFAIL"};
              }
              if (empty_) {
                  return {};
              }
              Mock::DnsAnswerVector result;
              if (query.type != Mock::RecordType::kSvcb) {
                  if (addresses_ready_ && query.type == Mock::RecordType::kA) {
                      return {{Mock::RecordType::kA, engine::io::Sockaddr::MakeIPSocketAddress("192.0.2.1"), 60}};
                  }
                  return {};
              }
              if (!expected_owner_.empty() && query.name != expected_owner_) {
                  return {};
              }
              for (const auto& record : response_.records) {
                  result.push_back(Mock::MakeSvcbAnswer(record, wire_ttl_));
              }
              for (const auto& [target, addresses] : response_.additional) {
                  for (const auto& address : addresses.addrs) {
                      const auto type =
                          address.Domain() == engine::io::AddrDomain::kInet
                              ? Mock::RecordType::kA
                              : Mock::RecordType::kAAAA;
                      result.push_back(
                          {type,
                           address,
                           static_cast<int>(addresses.ttl.count()),
                           target,
                           Mock::DnsAnswer::Section::kAdditional}
                      );
                  }
              }
              return result;
          }),
          resolver_(engine::current_task::GetTaskProcessor(), MakeConfig()),
          discovery_("_postgresql.example", Bootstrap(), resolver_, [this](const pg::DsnList& dsns) {
              applied_ = dsns;
              ++updates_;
          }) {}

    ::userver::static_config::DnsClient MakeConfig() const {
        ::userver::static_config::DnsClient config;
        config.hosts_file_path = "/dev/null";
        config.network_custom_servers = {mock_.GetServerAddress()};
        config.network_attempts = 1;
        return config;
    }

    std::atomic<bool> fail_{false};
    std::atomic<bool> empty_{false};
    std::atomic<bool> addresses_ready_{false};
    std::atomic<int> wire_ttl_{0};
    Response response_{Membership()};
    std::string expected_owner_;
    Mock mock_;
    clients::dns::Resolver resolver_;
    pg::DsnList applied_;
    int updates_{0};
    pg::detail::SvcbDiscovery discovery_;
};

UTEST_F(PostgresSvcbDiscovery, FailedLookupKeepsLastGoodMembership) {
    EXPECT_EQ(discovery_.Refresh(), std::chrono::seconds{1});
    const auto before = applied_;
    fail_ = true;

    UEXPECT_THROW(discovery_.Refresh(), clients::dns::NotResolvedException);

    EXPECT_EQ(applied_, before);
    EXPECT_EQ(updates_, 1);
}

UTEST_F(PostgresSvcbDiscovery, MalformedRecordDoesNotShrinkLastGoodMembership) {
    response_.records.push_back({2, "third.example", {}});
    discovery_.Refresh();
    const auto before = applied_;
    response_.records.back().params[3] = "bad";

    UEXPECT_THROW(discovery_.Refresh(), clients::dns::NotResolvedException);

    EXPECT_EQ(applied_, before);
    EXPECT_EQ(updates_, 1);
}

UTEST_F(PostgresSvcbDiscovery, FailedPeriodicLookupResetsLongTtlRetry) {
    discovery_.Start("test-svcb-retry");
    // Inject the settings produced by a successful long-TTL callback, without
    // waiting an hour or relying on c-ares's optional query-cache expiration.
    using Peer = pg::detail::SvcbDiscoveryTestPeer;
    Peer::SetPreviousLongTtl(discovery_);
    fail_ = true;

    EXPECT_TRUE(Peer::RunStep(discovery_));

    const auto settings = Peer::Settings(discovery_);
    EXPECT_EQ(settings.period, std::chrono::seconds{5});
    EXPECT_EQ(settings.distribution, std::chrono::milliseconds{0});
}

UTEST_F(PostgresSvcbDiscovery, PrepareDiscoversBeforeClusterConstruction) {
    const auto initial = discovery_.Prepare();

    EXPECT_EQ(initial, pg::detail::MakeSvcbDsnList(kBootstrap, Membership()));
    EXPECT_EQ(updates_, 0);
    discovery_.Start("test-svcb-prepared");
    EXPECT_EQ(updates_, 0);
}

UTEST_F(PostgresSvcbDiscovery, PreparedDiscoveryRequiresAnApplyTargetBeforeStart) {
    pg::detail::SvcbDiscovery discovery{"_postgresql.example", Bootstrap(), resolver_, {}};
    discovery.Prepare();

    UEXPECT_THROW(discovery.Start("test-svcb-unbound"), clients::dns::InvalidConfigException);
}

UTEST_F(PostgresSvcbDiscovery, PreparedDiscoveryCanBindItsTargetAfterConstruction) {
    pg::detail::SvcbDiscovery discovery{"_postgresql.example", Bootstrap(), resolver_, {}};
    const auto initial = discovery.Prepare();
    auto target = std::make_shared<pg::DsnList>(initial);
    const auto bound_target = target;
    discovery.Start("test-svcb-bound", [target](const pg::DsnList& dsns) { *target = dsns; });
    using Peer = pg::detail::SvcbDiscoveryTestPeer;
    Peer::Suspend(discovery);
    // The task keeps its bound target even after the caller releases its copy.
    target.reset();
    response_.records.push_back({2, "third.example", {}});

    EXPECT_TRUE(Peer::RunStep(discovery));

    EXPECT_EQ(*bound_target, pg::detail::MakeSvcbDsnList(kBootstrap, response_));
}

UTEST_F(PostgresSvcbDiscovery, InitialFailureKeepsBootstrapWithoutApplying) {
    fail_ = true;

    const auto initial = discovery_.Prepare();

    EXPECT_EQ(initial, Bootstrap());
    EXPECT_EQ(updates_, 0);

    fail_ = false;
    addresses_ready_ = true;
    const auto fallback =
        discovery_.GetAddressHints()
            ->Resolve(initial.front(), resolver_, engine::Deadline::FromDuration(utest::kMaxTestWaitTime));
    EXPECT_EQ(ReadOptions(fallback).at("host"), "bootstrap.example");
}

UTEST_F(PostgresSvcbDiscovery, ServiceDsnDiscoversMembersBeforeConnecting) {
    const auto config = formats::yaml::FromString(R"(
# /// [PostgreSQL SVCB discovery config]
dbconnection: 'postgresql://app@cluster.example.com/app?sslmode=verify-full'
dns-svcb: true
# /// [PostgreSQL SVCB discovery config]
)");
    yaml_config::impl::Validate(yaml_config::YamlConfig(config, {}), components::Postgres::GetStaticConfigSchema());
    const pg::Dsn service{config["dbconnection"].As<std::string>()};
    expected_owner_ = "_postgresql.cluster.example.com";
    response_.records = {{1, "pg1.cluster.example.com", {}}, {2, "pg2.cluster.example.com", {}}};
    pg::detail::SvcbDiscovery discovery{std::nullopt, pg::SplitByHost(service), resolver_, {}};

    const auto members = discovery.Prepare();

    ASSERT_EQ(members.size(), 2);
    EXPECT_EQ(pg::GetHostPort(members.front()), "pg1.cluster.example.com:5432");
    EXPECT_EQ(pg::GetHostPort(members.back()), "pg2.cluster.example.com:5432");
    EXPECT_EQ(ReadOptions(members.front()).at("sslmode"), "verify-full");
}

UTEST_F(PostgresSvcbDiscovery, ServiceDsnDoesNotFallBackToStandalone) {
    fail_ = true;
    pg::detail::SvcbDiscovery discovery{std::nullopt, {kBootstrap}, resolver_, {}};

    UEXPECT_THROW(discovery.Prepare(), clients::dns::NotResolvedException);
}

UTEST_F(PostgresSvcbDiscovery, ServiceDsnRequiresOneClusterName) {
    using Error = clients::dns::InvalidConfigException;
    UEXPECT_THROW((pg::detail::SvcbDiscovery{std::nullopt, Bootstrap(), resolver_, {}}), Error);
    UEXPECT_THROW((pg::detail::SvcbDiscovery{std::nullopt, {pg::Dsn{"dbname=app"}}, resolver_, {}}), Error);
    UEXPECT_THROW((pg::detail::SvcbDiscovery{std::nullopt, {pg::Dsn{"host=127.0.0.1"}}, resolver_, {}}), Error);
}

UTEST_F(PostgresSvcbDiscovery, ServiceDsnRotatesCredentialsOnlyForTheOriginalService) {
    const pg::Dsn service{"host=cluster.example user=app"};
    response_.records = {{1, "pg1.cluster.example", {}}, {2, "pg2.cluster.example", {}}};
    pg::detail::SvcbDiscovery
        discovery{std::nullopt, {service}, resolver_, [this](const pg::DsnList& dsns) {
                      applied_ = dsns;
                      ++updates_;
                  }};
    discovery.Prepare();
    discovery.UpdateBootstrap({pg::Dsn{"host=CLUSTER.example. user=app password=rotated"}});
    ASSERT_EQ(applied_.size(), 2);
    EXPECT_EQ(ReadOptions(applied_.front()).at("password"), "rotated");

    UEXPECT_THROW(
        discovery.UpdateBootstrap({pg::Dsn{"host=other.example user=other"}}),
        clients::dns::InvalidConfigException
    );
    EXPECT_EQ(updates_, 1);
}

UTEST_F(PostgresSvcbDiscovery, SingleBootstrapIsRejectedBeforeClusterConstruction) {
    UEXPECT_THROW(
        (pg::detail::SvcbDiscovery{"_postgresql.example", {kBootstrap}, resolver_, [](const pg::DsnList&) {}}),
        clients::dns::InvalidConfigException
    );
}

UTEST_F(PostgresSvcbDiscovery, SingleBootstrapUpdateKeepsLastGoodMembership) {
    discovery_.Refresh();
    const auto before = applied_;

    UEXPECT_THROW(discovery_.UpdateBootstrap({kBootstrap}), clients::dns::InvalidConfigException);

    EXPECT_EQ(applied_, before);
}

UTEST_F(PostgresSvcbDiscovery, ServiceDsnUsesClusterIdentityForSiblingTargets) {
    const pg::Dsn service{"postgresql://app@c-example.db.test/app?sslmode=verify-full"};
    expected_owner_ = "_postgresql.c-example.db.test";
    response_.records = {{1, "a.db.test", {}}, {2, "b.db.test", {}}};
    response_.additional["a.db.test"] = {
        {engine::io::Sockaddr::MakeIPSocketAddress("192.0.2.2"),
         engine::io::Sockaddr::MakeIPSocketAddress("192.0.2.3")},
        std::chrono::seconds{60}
    };
    pg::detail::SvcbDiscovery discovery{std::nullopt, {service}, resolver_, {}};
    const auto members = discovery.Prepare();
    ASSERT_EQ(members.size(), 2);
    EXPECT_EQ(pg::GetHostPort(members.front()), "a.db.test:5432");
    const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
    const auto resolved = ReadOptions(discovery.GetAddressHints()->Resolve(members.front(), resolver_, deadline));
    EXPECT_EQ(resolved.at("host"), "c-example.db.test,c-example.db.test");
    EXPECT_EQ(resolved.at("hostaddr"), "192.0.2.2,192.0.2.3");
    EXPECT_EQ(resolved.at("sslmode"), "verify-full");

    addresses_ready_ = true;
    const auto ordinary = ReadOptions(discovery.GetAddressHints()->Resolve(members.back(), resolver_, deadline));
    EXPECT_EQ(ordinary.at("host"), "c-example.db.test");
    EXPECT_EQ(ordinary.at("hostaddr"), "192.0.2.1");
}

UTEST_F(PostgresSvcbDiscovery, AddressHintsBelongOnlyToDiscoveryConnections) {
    response_.records.back().params[4] = std::string{"\xc0\0\2\1", 4};

    discovery_.Refresh();

    EXPECT_EQ(ReadOptions(applied_.front()).count("hostaddr"), 0);
    const auto resolved =
        discovery_.GetAddressHints()
            ->Resolve(applied_.front(), resolver_, engine::Deadline::FromDuration(utest::kMaxTestWaitTime));
    EXPECT_EQ(ReadOptions(resolved).at("hostaddr"), "192.0.2.1");
    EXPECT_EQ(ReadOptions(resolved).at("host"), "example");
    UEXPECT_THROW(
        resolver_.Resolve("primary.example", engine::Deadline::FromDuration(utest::kMaxTestWaitTime)),
        clients::dns::NotResolvedException
    );
}

TEST(PostgresSvcb, PrivateHintsPreservePoolHostAndDeduplicateAddresses) {
    auto response = Membership();
    response.records.back().params[4] = std::string{"\xc0\0\2\1\xc0\0\2\1\xc0\0\2\2", 12};

    pg::detail::DsnAddressHints::Entries hints;
    const auto dsns = pg::detail::MakeSvcbDsnList(kBootstrap, response, &hints);

    EXPECT_EQ(ReadOptions(dsns.front()).at("host"), "primary.example");
    EXPECT_EQ(ReadOptions(dsns.front()).count("hostaddr"), 0);
    const auto& addresses = hints.at({"primary.example", "6432"}).addresses;
    ASSERT_EQ(addresses.size(), 2);
    EXPECT_EQ(addresses[0].PrimaryAddressString(), "192.0.2.1");
    EXPECT_EQ(addresses[1].PrimaryAddressString(), "192.0.2.2");
}

TEST(PostgresSvcb, PrivateHintsKeepOriginalResponseExpiry) {
    auto response = Membership();
    response.records.back().params[4] = std::string{"\xc0\0\2\1", 4};
    response.additional["replica.example"] =
        {{engine::io::Sockaddr::MakeIPSocketAddress("192.0.2.3")}, std::chrono::seconds{2}};
    const auto received_at = std::chrono::steady_clock::now() - std::chrono::hours{1};
    pg::detail::DsnAddressHints::Entries hints;

    pg::detail::MakeSvcbDsnList(kBootstrap, response, &hints, received_at);

    EXPECT_EQ(hints.at({"primary.example", "6432"}).expires.GetTimePoint(), received_at + response.ttl);
    EXPECT_EQ(hints.at({"replica.example", "5433"}).expires.GetTimePoint(), received_at + std::chrono::seconds{2});
}

UTEST_F(PostgresSvcbDiscovery, OwnerMustIncludeAClusterHostname) {
    UEXPECT_THROW(
        (pg::detail::SvcbDiscovery{"_5432._postgresql", Bootstrap(), resolver_, {}}),
        clients::dns::InvalidConfigException
    );
}

UTEST_F(PostgresSvcbDiscovery, ClusterIdentitySkipsAllLeadingServiceLabels) {
    pg::DsnList applied;
    pg::detail::SvcbDiscovery discovery{
        "_5432._postgresql.example", Bootstrap(), resolver_, [&](const pg::DsnList& dsns) { applied = dsns; }
    };

    addresses_ready_ = true;
    discovery.Refresh();

    const auto resolved =
        discovery.GetAddressHints()
            ->Resolve(applied.front(), resolver_, engine::Deadline::FromDuration(utest::kMaxTestWaitTime));
    EXPECT_EQ(ReadOptions(resolved).at("host"), "example");
}

UTEST_F(PostgresSvcbDiscovery, EmptyAnswerKeepsLastGoodMembership) {
    discovery_.Refresh();
    const auto before = applied_;
    empty_ = true;

    UEXPECT_THROW(discovery_.Refresh(), clients::dns::NotResolvedException);

    EXPECT_EQ(applied_, before);
    EXPECT_EQ(updates_, 1);
}

UTEST_F(PostgresSvcbDiscovery, RepeatedMembershipDoesNotReapply) {
    discovery_.Refresh();
    discovery_.Refresh();

    EXPECT_EQ(updates_, 1);
}

UTEST_F(PostgresSvcbDiscovery, VerifiedAddressesDoNotReapplyMembership) {
    response_.records.back().params[4] = std::string{"\xc0\0\2\1", 4};
    discovery_.Refresh();
    const auto before = applied_;
    addresses_ready_ = true;
    resolver_.FlushNetworkCache();
    resolver_.Resolve("primary.example", engine::Deadline::FromDuration(utest::kMaxTestWaitTime));

    discovery_.Refresh();

    EXPECT_EQ(applied_, before);
    EXPECT_EQ(updates_, 1);
}

UTEST_F(PostgresSvcbDiscovery, RefreshesPrivateAdditionalBeforeItExpires) {
    wire_ttl_ = 600;
    response_.additional["primary.example"] =
        {{engine::io::Sockaddr::MakeIPSocketAddress("192.0.2.1")}, std::chrono::seconds{2}};

    EXPECT_EQ(discovery_.Refresh(), std::chrono::seconds{2});
}

UTEST_F(PostgresSvcbDiscovery, NormalAddressesTakePrecedenceOverHints) {
    response_.records.back().params[4] = std::string{"\xc0\0\2\2", 4};
    discovery_.Refresh();
    addresses_ready_ = true;
    resolver_.Resolve("primary.example", engine::Deadline::FromDuration(utest::kMaxTestWaitTime));

    const auto resolved =
        discovery_.GetAddressHints()
            ->Resolve(applied_.front(), resolver_, engine::Deadline::FromDuration(utest::kMaxTestWaitTime));

    EXPECT_EQ(ReadOptions(resolved).at("hostaddr"), "192.0.2.1");
    EXPECT_EQ(ReadOptions(resolved).at("host"), "example");
}

UTEST_F_MT(PostgresSvcbDiscovery, StartAlongsideSecretsUpdates, 2) {
    response_.records.back().params[4] = std::string{"\xc0\0\2\1", 4};
    discovery_.Prepare();
    auto updates = engine::AsyncNoTracing([&] {
        for (int i = 0; i < 100; ++i) {
            discovery_.UpdateBootstrap(Bootstrap());
        }
    });
    discovery_.Start("test-svcb-secrets-race");
    updates.Get();

    EXPECT_EQ(updates_, 0);
    EXPECT_EQ(discovery_.Prepare(), pg::detail::MakeSvcbDsnList(kBootstrap, response_));
}

UTEST_F(PostgresSvcbDiscovery, SecretsUpdatePreservesDiscoveredAddresses) {
    discovery_.Refresh();
    const pg::Dsn rotated{
        "host=new-bootstrap.example port=5433 dbname=app user=alice password=rotated sslmode=verify-full"
    };

    discovery_.UpdateBootstrap(Bootstrap(rotated));

    EXPECT_EQ(applied_, pg::detail::MakeSvcbDsnList(rotated, response_));
    EXPECT_EQ(updates_, 2);
}

UTEST_F(PostgresSvcbDiscovery, SecretsPortUpdatePreservesPrivateHints) {
    wire_ttl_ = 60;
    response_.records.front().params[4] = std::string{"\xc0\0\2\3", 4};
    discovery_.Refresh();
    const pg::Dsn rotated{
        "host=new-bootstrap.example port=6434 dbname=app user=alice password=rotated sslmode=verify-full"
    };

    discovery_.UpdateBootstrap(Bootstrap(rotated));

    EXPECT_EQ(pg::GetHostPort(applied_.front()), "primary.example:6432");
    EXPECT_EQ(pg::GetHostPort(applied_.back()), "replica.example:6434");
    const auto resolved =
        discovery_.GetAddressHints()
            ->Resolve(applied_.back(), resolver_, engine::Deadline::FromDuration(utest::kMaxTestWaitTime));
    EXPECT_EQ(ReadOptions(resolved).at("hostaddr"), "192.0.2.3");
    EXPECT_EQ(updates_, 2);
}
#endif

}  // namespace

USERVER_NAMESPACE_END
