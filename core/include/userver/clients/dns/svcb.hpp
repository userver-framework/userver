#pragma once

/// @file userver/clients/dns/svcb.hpp
/// @brief DNS Service Binding records (RFC 9460).

#include <chrono>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include <userver/clients/dns/common.hpp>

USERVER_NAMESPACE_BEGIN

namespace clients::dns {

/// A Service Binding record. Protocol-specific interpretation belongs to the caller.
struct SvcbRecord {
    /// Zero denotes AliasMode; non-zero priorities denote ServiceMode.
    std::uint16_t priority{0};
    /// DNS target name, with the root represented as ".".
    std::string target;
    /// Wire-format SvcParamValues, indexed by SvcParamKey.
    std::map<std::uint16_t, std::string> params;
};

/// A non-empty SVCB RRset and its minimum TTL.
struct SvcbResponse {
    /// Records at the requested owner, in DNS answer order.
    std::vector<SvcbRecord> records;
    /// Minimum TTL of the returned records.
    std::chrono::seconds ttl{0};
    /// An address RRset from Additional, with its minimum TTL.
    struct Addresses {
        AddrVector addrs;
        std::chrono::seconds ttl{0};
    };
    /// ServiceMode target addresses, keyed by lower-case name without a trailing dot.
    std::map<std::string, Addresses> additional{};
};

}  // namespace clients::dns

USERVER_NAMESPACE_END
