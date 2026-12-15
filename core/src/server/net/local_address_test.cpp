#include <server/net/local_address.hpp>

#include <sys/socket.h>
#include <unistd.h>

#include <array>

#include <fmt/format.h>

#include <engine/io/tests/net_listener.hpp>
#include <userver/engine/deadline.hpp>
#include <userver/engine/io/sockaddr.hpp>
#include <userver/engine/io/socket.hpp>
#include <userver/utest/utest.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

using engine::io::tests::IpVersion;

class ServerNetLocalAddressTcp : public ::testing::TestWithParam<IpVersion> {};

}  // namespace

UTEST_P(ServerNetLocalAddressTcp, AcceptedSocket) {
    engine::io::tests::TcpListener listener{GetParam()};
    auto [accepted, client] = listener.MakeSocketPair(engine::Deadline::FromDuration(utest::kMaxTestWaitTime));

    const auto local_address = server::net::GetLocalAddressOrUnspecified(accepted);

    EXPECT_EQ(local_address.Domain(), listener.addr.Domain());
    EXPECT_EQ(local_address.PrimaryAddressString(), listener.addr.PrimaryAddressString());
    ASSERT_TRUE(local_address.HasPort());
    EXPECT_EQ(local_address.Port(), listener.Port());
    // The server side of the connection, not the client's ephemeral port.
    EXPECT_EQ(local_address.Port(), client.Getpeername().Port());
}

INSTANTIATE_UTEST_SUITE_P(IpVersions, ServerNetLocalAddressTcp, ::testing::Values(IpVersion::kV6, IpVersion::kV4));

UTEST(ServerNetLocalAddress, UnixSocketHasNoPort) {
    std::array<int, 2> fds{};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds.data()), 0);
    engine::io::Socket socket{fds[0], engine::io::AddrDomain::kUnix};
    engine::io::Socket peer{fds[1], engine::io::AddrDomain::kUnix};

    engine::io::Sockaddr local_address;
    UEXPECT_NO_THROW(local_address = server::net::GetLocalAddressOrUnspecified(socket));

    EXPECT_EQ(local_address.Domain(), engine::io::AddrDomain::kUnix);
    EXPECT_FALSE(local_address.HasPort());
}

UTEST(ServerNetLocalAddress, UnavailableAddressIsUnspecified) {
    // getsockname() fails with ENOTSOCK on a pipe: a real failure of the system call, no mocking involved.
    std::array<int, 2> fds{};
    ASSERT_EQ(::pipe(fds.data()), 0);
    engine::io::Socket not_a_socket{fds[0]};
    engine::io::Socket write_end{fds[1]};

    engine::io::Sockaddr local_address = engine::io::Sockaddr::MakeLoopbackAddress();
    UEXPECT_NO_THROW(local_address = server::net::GetLocalAddressOrUnspecified(not_a_socket));

    EXPECT_EQ(local_address.Domain(), engine::io::AddrDomain::kUnspecified);
    EXPECT_FALSE(local_address.HasPort());
    // Handlers can still log or format it.
    EXPECT_EQ(fmt::to_string(local_address), "[unknown address]");
}

USERVER_NAMESPACE_END
