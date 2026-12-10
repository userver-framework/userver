#pragma once

#include <string>

#include <userver/storages/postgres/dsn.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::postgres::detail {

// Replaces the endpoint without retaining a bootstrap hostaddr. All other
// connection options (including credentials and TLS verification) are preserved.
Dsn WithEndpoint(const Dsn& dsn, const std::string& host, const std::string& port);

}  // namespace storages::postgres::detail

USERVER_NAMESPACE_END
