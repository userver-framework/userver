#pragma once

#include <userver/engine/io/sockaddr.hpp>
#include <userver/engine/io/socket.hpp>

USERVER_NAMESPACE_BEGIN

namespace server::net {

engine::io::Sockaddr GetLocalAddressOrUnspecified(engine::io::Socket& socket) noexcept;

}  // namespace server::net

USERVER_NAMESPACE_END
