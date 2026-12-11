#pragma once

#include <string>

#include <userver/clients/dns/common.hpp>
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

bool HasHostaddr(const Dsn& dsn);

}  // namespace storages::postgres::detail

USERVER_NAMESPACE_END
