#include <ares_version.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <string>

#include <userver/clients/dns/resolver.hpp>
#include <userver/utest/dns_server_mock.hpp>
#include <userver/utest/utest.hpp>
#include <userver/utils/mock_now.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

using Mock = utest::DnsServerMock;

auto MakeResolver(const Mock& mock) {
    ::userver::static_config::DnsClient config;
    config.hosts_file_path = "/dev/null";
    config.network_custom_servers = {mock.GetServerAddress()};
    config.network_attempts = 1;
    config.network_timeout = std::chrono::seconds{1};
    return std::make_unique<clients::dns::Resolver>(engine::current_task::GetTaskProcessor(), config);
}

}  // namespace

#if ARES_VERSION >= 0x011c00
UTEST(SvcbResolver, HintsDoNotPopulateSharedAddressCache) {
    Mock mock{[](const Mock::DnsQuery& query) -> Mock::DnsAnswerVector {
        if (query.type == Mock::RecordType::kSvcb) {
            return {Mock::MakeSvcbAnswer({1, "primary.example", {{4, std::string{"\xc0\0\2\1", 4}}}}, 60)};
        }
        if (query.type == Mock::RecordType::kA) {
            return {{query.type, engine::io::Sockaddr::MakeIPSocketAddress("192.0.2.9"), 60}};
        }
        return {};
    }};
    auto resolver = MakeResolver(mock);
    const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
    resolver->ResolveSvcb("_postgresql.cluster.example", deadline);

    const auto addrs = resolver->Resolve("primary.example", deadline);

    ASSERT_EQ(addrs.size(), 1);
    EXPECT_EQ(addrs.front().PrimaryAddressString(), "192.0.2.9");
}

UTEST(SvcbResolver, AdditionalAddressesAvoidAddressQueries) {
    std::atomic<int> queries{0};
    Mock mock{[&](const Mock::DnsQuery& query) -> Mock::DnsAnswerVector {
        ++queries;
        EXPECT_EQ(query.type, Mock::RecordType::kSvcb);
        return {
            Mock::MakeSvcbAnswer({1, "PRIMARY.example", {}}, 60),
            {Mock::RecordType::kA,
             engine::io::Sockaddr::MakeIPSocketAddress("192.0.2.1"),
             30,
             "primary.example",
             Mock::DnsAnswer::Section::kAdditional},
            {Mock::RecordType::kAAAA,
             engine::io::Sockaddr::MakeIPSocketAddress("2001:db8::1"),
             20,
             "primary.example",
             Mock::DnsAnswer::Section::kAdditional},
            {Mock::RecordType::kA,
             engine::io::Sockaddr::MakeIPSocketAddress("192.0.2.99"),
             30,
             "unrelated.example",
             Mock::DnsAnswer::Section::kAdditional}
        };
    }};
    auto resolver = MakeResolver(mock);
    const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);

    const auto response = resolver->ResolveSvcb("_postgresql.cluster.example", deadline);
    const auto addrs = resolver->Resolve("primary.example", deadline);

    ASSERT_EQ(addrs.size(), 2);
    EXPECT_EQ(addrs[0].PrimaryAddressString(), "2001:db8::1");
    EXPECT_EQ(addrs[1].PrimaryAddressString(), "192.0.2.1");
    EXPECT_EQ(queries, 1);
    ASSERT_EQ(response.additional.size(), 1);
    EXPECT_EQ(response.additional.at("primary.example").ttl, std::chrono::seconds{20});
}

UTEST(SvcbResolver, HintsAreReturnedForTheConsumer) {
    Mock mock{[&](const Mock::DnsQuery& query) -> Mock::DnsAnswerVector {
        if (query.type == Mock::RecordType::kSvcb) {
            return {Mock::MakeSvcbAnswer(
                {1,
                 "primary.example",
                 {{4, std::string{"\xc0\x00\x02\x01\xc0\x00\x02\x02", 8}},
                  {6, std::string{"\x20\x01\x0d\xb8\0\0\0\0\0\0\0\0\0\0\0\1", 16}}}},
                60
            )};
        }
        throw std::runtime_error{"SERVFAIL"};
    }};
    auto resolver = MakeResolver(mock);
    const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
    const auto response = resolver->ResolveSvcb("_postgresql.cluster.example", deadline);

    ASSERT_EQ(response.records.size(), 1);
    EXPECT_EQ(response.records.front().params.at(4).size(), 8);
    EXPECT_EQ(response.records.front().params.at(6).size(), 16);
}

UTEST(SvcbResolver, RefreshedHintsRemainInResponse) {
    int generation = 0;
    Mock mock{[&](const Mock::DnsQuery& query) -> Mock::DnsAnswerVector {
        if (query.type == Mock::RecordType::kSvcb) {
            const auto hint = ++generation == 1 ? std::string{"\xc0\0\2\1", 4} : std::string{"\xc0\0\2\2", 4};
            return {Mock::MakeSvcbAnswer({1, "primary.example", {{4, hint}}}, 0)};
        }
        throw std::runtime_error{"SERVFAIL"};
    }};
    auto resolver = MakeResolver(mock);
    const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
    resolver->ResolveSvcb("_postgresql.cluster.example", deadline);
    const auto response = resolver->ResolveSvcb("_postgresql.cluster.example", deadline);

    ASSERT_EQ(response.records.size(), 1);
    EXPECT_EQ(response.records.front().params.at(4), std::string("\xc0\0\2\2", 4));
}

UTEST(SvcbResolver, ZeroTtlAdditionalDoesNotPopulateCache) {
    Mock mock{[](const Mock::DnsQuery& query) -> Mock::DnsAnswerVector {
        if (query.type == Mock::RecordType::kSvcb) {
            return {
                Mock::MakeSvcbAnswer({1, "primary.example", {}}, 60),
                {Mock::RecordType::kA,
                 engine::io::Sockaddr::MakeIPSocketAddress("192.0.2.1"),
                 0,
                 "primary.example",
                 Mock::DnsAnswer::Section::kAdditional}
            };
        }
        if (query.type == Mock::RecordType::kA) {
            return {{query.type, engine::io::Sockaddr::MakeIPSocketAddress("192.0.2.9"), 60}};
        }
        return {};
    }};
    auto resolver = MakeResolver(mock);
    const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
    resolver->ResolveSvcb("_postgresql.cluster.example", deadline);

    const auto addrs = resolver->Resolve("primary.example", deadline);

    ASSERT_EQ(addrs.size(), 1);
    EXPECT_EQ(addrs.front().PrimaryAddressString(), "192.0.2.9");
}

UTEST(SvcbResolver, ExistingAddressesTakePrecedenceOverHints) {
    std::atomic<int> address_queries{0};
    Mock mock{[&](const Mock::DnsQuery& query) -> Mock::DnsAnswerVector {
        if (query.type == Mock::RecordType::kSvcb) {
            return {Mock::MakeSvcbAnswer({1, "primary.example", {{4, std::string{"\xc0\x00\x02\x01", 4}}}}, 60)};
        }
        ++address_queries;
        if (query.type == Mock::RecordType::kA) {
            return {{query.type, engine::io::Sockaddr::MakeIPSocketAddress("192.0.2.9"), 60}};
        }
        return {};
    }};
    auto resolver = MakeResolver(mock);
    const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
    resolver->Resolve("primary.example", deadline);
    const auto before = address_queries.load();
    resolver->ResolveSvcb("_postgresql.cluster.example", deadline);

    const auto addrs = resolver->Resolve("primary.example", deadline);

    ASSERT_EQ(addrs.size(), 1);
    EXPECT_EQ(addrs.front().PrimaryAddressString(), "192.0.2.9");
    EXPECT_EQ(address_queries, before);
}

UTEST(SvcbResolver, MissingAddressesUseNormalResolution) {
    std::atomic<int> address_queries{0};
    Mock mock{[&](const Mock::DnsQuery& query) -> Mock::DnsAnswerVector {
        if (query.type == Mock::RecordType::kSvcb) {
            return {Mock::MakeSvcbAnswer({1, "primary.example", {}}, 60)};
        }
        ++address_queries;
        if (query.type == Mock::RecordType::kA) {
            return {{query.type, engine::io::Sockaddr::MakeIPSocketAddress("192.0.2.1"), 60}};
        }
        return {};
    }};
    auto resolver = MakeResolver(mock);
    const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
    resolver->ResolveSvcb("_postgresql.cluster.example", deadline);

    const auto addrs = resolver->Resolve("primary.example", deadline);

    ASSERT_EQ(addrs.size(), 1);
    EXPECT_EQ(addrs.front().PrimaryAddressString(), "192.0.2.1");
    EXPECT_GT(address_queries, 0);
}

UTEST(SvcbResolver, AdditionalAddressesKeepTheirOwnTtl) {
    Mock mock{[](const Mock::DnsQuery& query) -> Mock::DnsAnswerVector {
        if (query.type == Mock::RecordType::kSvcb) {
            return {
                Mock::MakeSvcbAnswer({1, "primary.example", {}}, 60),
                {Mock::RecordType::kA,
                 engine::io::Sockaddr::MakeIPSocketAddress("192.0.2.1"),
                 30,
                 "primary.example",
                 Mock::DnsAnswer::Section::kAdditional}
            };
        }
        throw std::runtime_error{"SERVFAIL"};
    }};
    auto resolver = MakeResolver(mock);
    utils::datetime::MockNowSet({});
    const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
    resolver->ResolveSvcb("_postgresql.cluster.example", deadline);
    resolver->Resolve("primary.example", deadline);
    EXPECT_EQ(resolver->GetLookupSourceCounters().cached_stale.Load(), 0);

    utils::datetime::MockSleep(std::chrono::seconds{31});
    resolver->Resolve("primary.example", deadline);

    EXPECT_EQ(resolver->GetLookupSourceCounters().cached_stale.Load(), 1);
}

UTEST(SvcbResolver, RecordsAndMinimumTtl) {
    Mock mock{[](const Mock::DnsQuery& query) -> Mock::DnsAnswerVector {
        EXPECT_EQ(query.type, Mock::RecordType::kSvcb);
        EXPECT_EQ(query.name, "_postgresql.cluster.example");
        return {
            Mock::MakeSvcbAnswer({1, "primary.example", {{3, std::string{"\x19\x20", 2}}}}, 30),
            Mock::MakeSvcbAnswer({2, "replica.example", {{65280, "optional metadata"}}}, 60)
        };
    }};
    auto resolver = MakeResolver(mock);

    const auto response =
        resolver->ResolveSvcb("_postgresql.cluster.example", engine::Deadline::FromDuration(utest::kMaxTestWaitTime));

    ASSERT_EQ(response.records.size(), 2);
    EXPECT_EQ(response.ttl, std::chrono::seconds{30});
    EXPECT_EQ(response.records[0].target, "primary.example");
    EXPECT_EQ(response.records[0].priority, 1);
    EXPECT_EQ(response.records[0].params.at(3), std::string("\x19\x20", 2));
    EXPECT_EQ(response.records[1].target, "replica.example");
    EXPECT_EQ(response.records[1].params.at(65280), "optional metadata");
}

UTEST(SvcbResolver, EmptyRrsetIsAnError) {
    Mock mock{[](const auto&) { return Mock::DnsAnswerVector{}; }};
    auto resolver = MakeResolver(mock);

    UEXPECT_THROW(
        resolver->ResolveSvcb("_postgresql.cluster.example", engine::Deadline::FromDuration(utest::kMaxTestWaitTime)),
        clients::dns::NotResolvedException
    );
}

UTEST(SvcbResolver, ServerFailureIsAnError) {
    Mock mock{[](const auto&) -> Mock::DnsAnswerVector { throw std::runtime_error{"SERVFAIL"}; }};
    auto resolver = MakeResolver(mock);

    UEXPECT_THROW(
        resolver->ResolveSvcb("_postgresql.cluster.example", engine::Deadline::FromDuration(utest::kMaxTestWaitTime)),
        clients::dns::NotResolvedException
    );
}

UTEST(SvcbResolver, MalformedRdataIsAnError) {
    Mock mock{[](const auto& query) -> Mock::DnsAnswerVector {
        // Priority followed by a truncated target label.
        return {{query.type, std::string{"\0\1\x10short", 8}, 30}};
    }};
    auto resolver = MakeResolver(mock);

    UEXPECT_THROW(
        resolver->ResolveSvcb("_postgresql.cluster.example", engine::Deadline::FromDuration(utest::kMaxTestWaitTime)),
        clients::dns::NotResolvedException
    );
}
#else
UTEST(SvcbResolver, OldCaresReportsUnsupportedConfiguration) {
    Mock mock{[](const auto&) { return Mock::DnsAnswerVector{}; }};
    auto resolver = MakeResolver(mock);

    UEXPECT_THROW(
        resolver->ResolveSvcb("_postgresql.cluster.example", engine::Deadline{}),
        clients::dns::InvalidConfigException
    );
}
#endif

USERVER_NAMESPACE_END
