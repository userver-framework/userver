#include <ares_version.h>

#include <chrono>
#include <memory>
#include <stdexcept>
#include <string>

#include <userver/clients/dns/resolver.hpp>
#include <userver/utest/dns_server_mock.hpp>
#include <userver/utest/utest.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

using Mock = utest::DnsServerMock;

auto MakeResolver(const Mock& mock) {
    ::userver::static_config::DnsClient config;
    config.hosts_file_path = "/dev/null";
    config.network_custom_servers = {mock.GetServerAddress()};
    config.network_attempts = 1;
    config.network_timeout = utest::kMaxTestWaitTime;
    return std::make_unique<clients::dns::Resolver>(engine::current_task::GetTaskProcessor(), config);
}

}  // namespace

#if ARES_VERSION >= 0x011c00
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
