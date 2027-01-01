#pragma once

#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <variant>
#include <vector>

#include <userver/clients/dns/svcb.hpp>
#include <userver/engine/io/sockaddr.hpp>
#include <userver/engine/task/task.hpp>

USERVER_NAMESPACE_BEGIN

namespace engine::io::tests {
struct UdpListener;
}  // namespace engine::io::tests

namespace utest {

class DnsServerMock final {
public:
    enum class RecordType {
        kInvalid = 0,
        kA = 1,
        kAAAA = 28,
        kCname = 5,
        kSvcb = 64,  ///< Service Binding (RFC 9460).
    };

    struct DnsQuery {
        RecordType type{RecordType::kInvalid};
        std::string name;
    };

    struct DnsAnswer {
        enum class Section {
            kAnswer,      ///< Answer section, the default.
            kAdditional,  ///< Additional section, with an explicit record owner.
        };

        // For SVCB, a string is raw RDATA (also useful for malformed responses).
        using AnswerData = std::variant<std::monostate, engine::io::Sockaddr, std::string>;

        RecordType type{RecordType::kInvalid};
        AnswerData data;
        int ttl{0};
        /// Explicit owner, or the query name when empty.
        std::string name{};
        Section section{Section::kAnswer};
    };

    using DnsAnswerVector = std::vector<DnsAnswer>;

    struct NoAnswer : std::exception {};

    // throwing an exception will cause SERVFAIL
    using DnsHandler = std::function<DnsAnswerVector(const DnsQuery&)>;

    explicit DnsServerMock(DnsHandler);

    /// Encodes an SVCB answer; a manually supplied string may instead contain raw RDATA.
    static DnsAnswer MakeSvcbAnswer(const clients::dns::SvcbRecord& record, int ttl);

    std::string GetServerAddress() const;

private:
    void ProcessRequests();

    std::shared_ptr<engine::io::tests::UdpListener> listener_;
    DnsHandler handler_;
    engine::Task receiver_task_;
};

}  // namespace utest

USERVER_NAMESPACE_END
