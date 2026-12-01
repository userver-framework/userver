#include <ugrpc/impl/event_engine/nonblocking_socket.hpp>

#include <array>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstddef>
#include <span>
#include <utility>
#include <vector>

#include <sys/socket.h>
#include <sys/uio.h>

#include <gtest/gtest.h>

#include <engine/io/tests/net_listener.hpp>
#include <userver/utest/utest.hpp>
#include <userver/utils/assert.hpp>

#include <utils/ignore_signal_scope.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::impl::event_engine {
namespace {

const utils::IgnoreSignalScope ignore_sigpipe_like_components_run{SIGPIPE};

std::array<NonblockingSocket, 2> Pair() {
    std::array<int, 2> fds{};
    UINVARIANT(
        ::socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, fds.data()) == 0,
        "socketpair failed"
    );
    return {NonblockingSocket{fds[0]}, NonblockingSocket{fds[1]}};
}

}  // namespace

TEST(GrpcNonblockingSocket, TransfersByteAtIovecLimit) {
    auto [sender, receiver] = Pair();
    char sent = 'x';
    char received = 0;
    std::vector<iovec> outgoing(IOV_MAX);
    outgoing.back() = {&sent, 1};
    const MsgHdr send_message{outgoing};
    const iovec incoming{&received, 1};
    MsgHdr receive_message{std::span{&incoming, 1}};
    ASSERT_EQ(sender.SendMsg(send_message), 1);
    ASSERT_EQ(receiver.RecvMsg(receive_message), 1);
    EXPECT_EQ(received, sent);
    EXPECT_FALSE(receive_message.GetTcpInq().has_value());
}

UTEST(GrpcNonblockingSocket, TcpInqReportsBytesLeftAfterEachRead) {
    const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
    auto [sender, peer] = engine::io::tests::TcpListener{engine::io::tests::IpVersion::kV4}.MakeSocketPair(deadline);
    // Wait for both bytes to be queued before receiving the first one.
    peer.SetOption(SOL_SOCKET, SO_RCVLOWAT, 2);
    ASSERT_EQ(sender.SendAll("xy", 2, deadline), 2);
    ASSERT_TRUE(peer.WaitReadable(deadline));
    NonblockingSocket receiver{std::move(peer).Release()};
    if (!receiver.SetSocketTcpInq()) {
        ASSERT_EQ(errno, ENOPROTOOPT);
        GTEST_SKIP() << "TCP_INQ is unavailable on this kernel";
    }

    char byte{};
    const iovec incoming{&byte, 1};
    MsgHdr::TcpInqBuffer control;
    MsgHdr message{std::span{&incoming, 1}};
    message.SetTcpInqBuffer(control);
    ASSERT_EQ(receiver.RecvMsg(message), 1);
    EXPECT_EQ(byte, 'x');
    EXPECT_EQ(message.GetTcpInq(), 1);

    message.SetTcpInqBuffer(control);
    ASSERT_EQ(receiver.RecvMsg(message), 1);
    EXPECT_EQ(byte, 'y');
    EXPECT_EQ(message.GetTcpInq(), 0);
}

}  // namespace ugrpc::impl::event_engine

USERVER_NAMESPACE_END
