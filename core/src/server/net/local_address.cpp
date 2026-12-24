#include <server/net/local_address.hpp>

#include <exception>

#include <userver/logging/log.hpp>

USERVER_NAMESPACE_BEGIN

namespace server::net {

engine::io::Sockaddr GetLocalAddressOrUnspecified(engine::io::Socket& socket) noexcept {
    try {
        return socket.Getsockname();
    } catch (const std::exception& e) {
        LOG_LIMITED_WARNING() << "Failed to get the local address of fd " << socket.Fd() << ": " << e;
        return {};
    }
}

}  // namespace server::net

USERVER_NAMESPACE_END
