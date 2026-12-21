#include <userver/utest/utest.hpp>

#include <arpa/inet.h>
#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <climits>
#include <cstddef>
#include <cstdlib>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <engine/io/tests/net_listener.hpp>
#include <userver/compiler/thread_local.hpp>
#include <userver/engine/async.hpp>
#include <userver/engine/condition_variable.hpp>
#include <userver/engine/io/common.hpp>
#include <userver/engine/io/exception.hpp>
#include <userver/engine/io/multicast_membership.hpp>
#include <userver/engine/io/sockaddr.hpp>
#include <userver/engine/io/socket.hpp>
#include <userver/engine/mutex.hpp>
#include <userver/engine/single_consumer_event.hpp>
#include <userver/engine/single_use_event.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/engine/task/current_task.hpp>
#include <userver/engine/wait_any.hpp>
#include <userver/utils/fast_scope_guard.hpp>

#include <utils/check_syscall.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

namespace io = engine::io;
using Deadline = engine::Deadline;
using TcpListener = engine::io::tests::TcpListener;
using UdpListener = engine::io::tests::UdpListener;

std::pair<io::Socket, io::Socket> MakeUnixSocketPair() {
    // TCP ACKs can free send-buffer space even when the peer application does not read.
    // Unix sockets keep backpressure stable until the peer reads.
    std::array<int, 2> socket_fds{io::kInvalidFd, io::kInvalidFd};
    utils::CheckSyscallCustomException<
        io::IoSystemError>(::socketpair(AF_UNIX, SOCK_STREAM, 0, socket_fds.data()), "creating a Unix socket pair");

    utils::FastScopeGuard first_guard([fd = socket_fds[0]]() noexcept { ::close(fd); });
    utils::FastScopeGuard second_guard([fd = socket_fds[1]]() noexcept { ::close(fd); });

    io::Socket first{socket_fds[0]};
    first_guard.Release();
    io::Socket second{socket_fds[1]};
    second_guard.Release();
    return {std::move(first), std::move(second)};
}

}  // namespace

UTEST(Socket, NoblockScalarAndVector) {
    const auto deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);
    auto [sender, receiver] = TcpListener{}.MakeSocketPair(deadline);
    std::string first = "hello";
    std::string second = " world";
    const std::string payload = first + second;
    const std::array<iovec, 2> outgoing{{{first.data(), first.size()}, {second.data(), second.size()}}};
    std::string received(payload.size(), '\0');
    const std::array<iovec, 2> incoming{
        {{received.data(), first.size()}, {received.data() + first.size(), second.size()}}
    };
    {
        const compiler::CoroutineSwitchBanScope no_switch;
        EXPECT_FALSE(receiver.RecvNoblock(incoming));
        ASSERT_EQ(sender.SendNoblock(payload.data(), payload.size()), payload.size());
    }
    ASSERT_EQ(receiver.RecvAll(received.data(), received.size(), deadline), received.size());
    EXPECT_EQ(received, payload);
    std::fill(received.begin(), received.end(), '\0');
    {
        const compiler::CoroutineSwitchBanScope no_switch;
        ASSERT_EQ(sender.SendNoblock(outgoing), payload.size());
    }
    ASSERT_TRUE(receiver.WaitReadable(deadline));
    {
        const compiler::CoroutineSwitchBanScope no_switch;
        ASSERT_EQ(receiver.RecvNoblock(incoming), received.size());
    }
    EXPECT_EQ(received, payload);
    sender.Close();
    ASSERT_TRUE(receiver.WaitReadable(deadline));
    EXPECT_EQ(receiver.RecvNoblock(incoming), 0);
    receiver.Close();
    UEXPECT_THROW((void)receiver.RecvNoblock(incoming), io::IoException);
    UEXPECT_THROW((void)sender.SendNoblock(outgoing), io::IoException);
}

UTEST(Socket, SendNoblockBackpressureAndClosedPeer) {
    constexpr int kSendBufferSize = 4096;
    constexpr std::size_t kPayloadSize = 1024 * 1024;
    const auto deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);
    auto [sender, receiver] = TcpListener{}.MakeSocketPair(deadline);
    sender.SetOption(SOL_SOCKET, SO_SNDBUF, kSendBufferSize);
    std::string payload(kPayloadSize, 'x');
    const std::array<iovec, 1> outgoing{{{payload.data(), payload.size()}}};
    {
        const compiler::CoroutineSwitchBanScope no_switch;
        while (const auto sent = sender.SendNoblock(payload.data(), payload.size())) {
            ASSERT_GT(*sent, 0);
            ASSERT_FALSE(deadline.IsReached());
        }
        while (const auto sent = sender.SendNoblock(outgoing)) {
            ASSERT_GT(*sent, 0);
            ASSERT_FALSE(deadline.IsReached());
        }
    }
    const linger reset_on_close{.l_onoff = 1, .l_linger = 0};
    receiver.SetOption(SOL_SOCKET, SO_LINGER, &reset_on_close, sizeof(reset_on_close));
    receiver.Close();
    ASSERT_TRUE(sender.WaitReadable(deadline));
    UEXPECT_THROW((void)sender.SendNoblock(payload.data(), payload.size()), io::IoSystemError);
    UEXPECT_THROW((void)sender.SendNoblock(outgoing), io::IoSystemError);
}

UTEST(Socket, NoblockEmptyBuffers) {
    constexpr std::size_t kLeadingEmptyBuffers = IOV_MAX + 1;
    const auto deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);
    auto [sender, receiver] = TcpListener{}.MakeSocketPair(deadline);
    std::string payload = "data";
    std::string received(payload.size(), '\0');
    std::vector<iovec> outgoing(kLeadingEmptyBuffers);
    std::vector<iovec> incoming(kLeadingEmptyBuffers);

    {
        const compiler::CoroutineSwitchBanScope no_switch;
        EXPECT_EQ(sender.SendNoblock(payload.data(), 0), 0);
        EXPECT_EQ(sender.SendNoblock({}), 0);
        EXPECT_EQ(receiver.RecvNoblock({}), 0);
        EXPECT_EQ(sender.SendNoblock(outgoing), 0);
        EXPECT_EQ(receiver.RecvNoblock(incoming), 0);
        outgoing.push_back({payload.data(), payload.size()});
        ASSERT_EQ(sender.SendNoblock(outgoing), payload.size());
    }
    incoming.push_back({received.data(), received.size()});
    ASSERT_TRUE(receiver.WaitReadable(deadline));
    ASSERT_EQ(receiver.RecvNoblock(incoming), payload.size());
    EXPECT_EQ(received, payload);
}

UTEST(Socket, NoblockIovecLimit) {
    constexpr std::size_t kBufferCount = IOV_MAX + 1;
    const auto deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);
    auto [sender, receiver] = TcpListener{}.MakeSocketPair(deadline);
    char byte = 'x';
    const std::vector<iovec> outgoing(kBufferCount, iovec{&byte, sizeof(byte)});
    std::string received(kBufferCount, '\0');
    std::vector<iovec> incoming(kBufferCount);
    for (std::size_t i = 0; i < incoming.size(); ++i) {
        incoming[i] = {received.data() + i, sizeof(byte)};
    }

    {
        const compiler::CoroutineSwitchBanScope no_switch;
        ASSERT_EQ(sender.SendNoblock(outgoing), IOV_MAX);
        ASSERT_EQ(sender.SendNoblock(std::span{outgoing}.last(1)), 1);
    }
    ASSERT_TRUE(receiver.WaitReadable(deadline));
    ASSERT_EQ(receiver.RecvNoblock(incoming), IOV_MAX);
    EXPECT_EQ(received, std::string(IOV_MAX, byte) + '\0');
    ASSERT_TRUE(receiver.WaitReadable(deadline));
    ASSERT_EQ(receiver.RecvNoblock(std::span{incoming}.last(1)), 1);
    EXPECT_EQ(received, std::string(kBufferCount, byte));
}

UTEST(Socket, ConnectFail) {
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    auto addr = io::Sockaddr::MakeLoopbackAddress();
    addr.SetPort(23);
    io::Socket telnet_socket{addr.Domain(), io::SocketType::kStream};
    try {
        telnet_socket.Connect(addr, test_deadline);
        FAIL() << "Connection to 23/tcp succeeded";
    } catch (const io::IoSystemError& ex) {
        // oh come on, system and generic categories don't match =/
        // default_error_category() fixed only in GCC 9.1 (PR libstdc++/60555)
        EXPECT_EQ(static_cast<int>(std::errc::connection_refused), ex.Code().value());
    }
}

UTEST(Socket, ListenConnect) {
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener listener;

    EXPECT_EQ("::1", listener.socket.Getsockname().PrimaryAddressString());

    const int old_reuseaddr = listener.socket.GetOption(SOL_SOCKET, SO_REUSEADDR);
    listener.socket.SetOption(SOL_SOCKET, SO_REUSEADDR, !old_reuseaddr);
    EXPECT_EQ(!old_reuseaddr, listener.socket.GetOption(SOL_SOCKET, SO_REUSEADDR));
    listener.socket.SetOption(SOL_SOCKET, SO_REUSEADDR, old_reuseaddr);
    EXPECT_EQ(old_reuseaddr, listener.socket.GetOption(SOL_SOCKET, SO_REUSEADDR));

    UEXPECT_THROW(
        [[maybe_unused]] auto socket = listener.socket.Accept(Deadline::FromDuration(std::chrono::milliseconds(10))),
        io::IoTimeout
    );

    engine::Mutex ports_mutex;
    engine::ConditionVariable ports_cv;
    bool are_ports_filled = false;

    uint16_t first_client_port = 0;
    uint16_t second_client_port = 0;
    uint16_t third_client_port = 0;
    auto listen_task = engine::AsyncNoTracing([&] {
        auto first_client = listener.socket.Accept(test_deadline);
        EXPECT_TRUE(first_client.IsValid());
        auto second_client = listener.socket.Accept(test_deadline);
        EXPECT_TRUE(second_client.IsValid());
        auto third_client = listener.socket.Accept(test_deadline);
        EXPECT_TRUE(third_client.IsValid());

        EXPECT_EQ("::1", first_client.Getsockname().PrimaryAddressString());
        EXPECT_EQ("::1", first_client.Getpeername().PrimaryAddressString());
        EXPECT_EQ("::1", second_client.Getsockname().PrimaryAddressString());
        EXPECT_EQ("::1", second_client.Getpeername().PrimaryAddressString());
        EXPECT_EQ("::1", third_client.Getsockname().PrimaryAddressString());
        EXPECT_EQ("::1", third_client.Getpeername().PrimaryAddressString());

        {
            const std::lock_guard<engine::Mutex> lock(ports_mutex);
            first_client_port = first_client.Getpeername().Port();
            second_client_port = second_client.Getpeername().Port();
            third_client_port = third_client.Getpeername().Port();
            are_ports_filled = true;
            ports_cv.NotifyOne();
        }
        EXPECT_EQ(listener.Port(), first_client.Getsockname().Port());
        EXPECT_EQ(listener.Port(), second_client.Getsockname().Port());
        EXPECT_EQ(listener.Port(), third_client.Getsockname().Port());

        char c = 0;
        ASSERT_EQ(1, second_client.RecvSome(&c, 1, test_deadline));
        EXPECT_EQ('2', c);
        ASSERT_EQ(1, first_client.RecvAll(&c, 1, test_deadline));
        EXPECT_EQ('1', c);
        for (int64_t bytes_read = 0; bytes_read < 1;) {
            const auto opt_read = third_client.RecvNoblock(&c, 1);
            if (opt_read && *opt_read > 0) {
                bytes_read += *opt_read;
                ASSERT_EQ(1, *opt_read);
                EXPECT_EQ('3', c);
            } else if (test_deadline.IsReached()) {
                FAIL() << "third_client: deadline is reached w/o value being set";
                break;
            }
        }
    });

    io::Socket first_client{listener.addr.Domain(), TcpListener::kType};
    EXPECT_TRUE(first_client.IsValid());
    first_client.Connect(listener.addr, test_deadline);
    io::Socket second_client{listener.addr.Domain(), TcpListener::kType};
    EXPECT_TRUE(second_client.IsValid());
    second_client.Connect(listener.addr, test_deadline);
    io::Socket third_client{listener.addr.Domain(), TcpListener::kType};
    EXPECT_TRUE(third_client.IsValid());
    third_client.Connect(listener.addr, test_deadline);

    {
        std::unique_lock<engine::Mutex> lock(ports_mutex);
        ASSERT_TRUE(ports_cv.Wait(lock, [&] { return are_ports_filled; }));
    }

    EXPECT_EQ(first_client_port, first_client.Getsockname().Port());
    EXPECT_EQ(listener.Port(), first_client.Getpeername().Port());
    EXPECT_EQ(second_client_port, second_client.Getsockname().Port());
    EXPECT_EQ(listener.Port(), second_client.Getpeername().Port());
    EXPECT_EQ(third_client_port, third_client.Getsockname().Port());
    EXPECT_EQ(listener.Port(), third_client.Getpeername().Port());

    ASSERT_EQ(1, first_client.SendAll("1", 1, test_deadline));
    ASSERT_EQ(1, second_client.SendAll("2", 1, test_deadline));
    ASSERT_EQ(1, third_client.SendAll("3", 1, test_deadline));
    listen_task.Get();
}

UTEST(Socket, ReleaseReuse) {
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener listener;

    io::Socket client{listener.addr.Domain(), TcpListener::kType};
    client.Connect(listener.addr, test_deadline);
    const int old_fd = client.Fd();

    int fd = -1;
    while (fd != old_fd) {
        EXPECT_EQ(0, ::close(std::move(client).Release()));
        client = engine::io::Socket{listener.addr.Domain(), TcpListener::kType};
        UASSERT_NO_THROW(client.Connect(listener.addr, test_deadline));
        fd = client.Fd();
    }
}

UTEST(Socket, Closed) {
    io::Socket closed_socket;
    EXPECT_FALSE(closed_socket.IsValid());
    std::array<std::byte, 1> buffer{};
    UEXPECT_THROW(static_cast<void>(closed_socket.StartRecv(buffer)), io::IoException);
    EXPECT_EQ(io::kInvalidFd, closed_socket.Fd());
    EXPECT_EQ(io::kInvalidFd, std::move(closed_socket).Release());
}

UTEST(Socket, SendAllVector) {
    const auto deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener listener;
    EXPECT_EQ("::1", listener.socket.Getsockname().PrimaryAddressString());
    EXPECT_EQ(listener.Port(), listener.socket.Getsockname().Port());

    size_t bytes_read = 0;
    auto sockets = listener.MakeSocketPair(deadline);
    auto listen_task = engine::AsyncNoTracing([&sockets, &deadline, &bytes_read] {
        std::array<char, 18> buf = {};
        bytes_read = sockets.first.ReadSome(buf.data(), buf.size(), deadline);
        EXPECT_EQ(std::string(buf.data(), bytes_read), "datachunk 1chunk 2");
    });

    /// [send vector data in socket]
    const auto bytes_sent = sockets.second.SendAll({{"data", 4}, {"chunk 1", 7}, {"chunk 2", 7}}, deadline);
    /// [send vector data in socket]

    listen_task.Get();
    EXPECT_EQ(bytes_sent, bytes_read);
}

UTEST(Socket, StartRecvSurvivesAwaiterRemoval) {
    ASSERT_EQ(engine::current_task::GetWorkerCount(), 1u) << "WaitAny must subscribe to both before response is ready";

    const auto deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);
    auto [sender, receiver] = MakeUnixSocketPair();
    std::array<std::byte, 1> buffer{};
    auto read = receiver.StartRecv(buffer);
    engine::SingleUseEvent response;
    auto handler = engine::AsyncNoTracing([&response] { response.Send(); });

    // Destroy the first WaitAnyContext here to check that RemoveAwaiter leaves the read pending for the next context.
    ASSERT_EQ(engine::MakeWaitAny(read, response).WaitUntil(deadline), 1u);
    handler.Get();

    ASSERT_EQ(sender.SendAll("x", 1, deadline), 1u);
    ASSERT_EQ(engine::MakeWaitAny(read).WaitUntil(deadline), 0u);
    EXPECT_EQ(read.Get(deadline), 1u);
    EXPECT_EQ(buffer.front(), std::byte{'x'});
}

UTEST(Socket, StartRecvTimeoutReleasesBuffer) {
    const auto deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);
    auto [sender, receiver] = MakeUnixSocketPair();
    std::array<std::byte, 1> buffer{};
    auto read = receiver.StartRecv(buffer);
    UEXPECT_THROW(static_cast<void>(read.Get(Deadline::Passed())), io::IoTimeout);
    ASSERT_EQ(sender.SendAll("x", 1, deadline), 1u);
    ASSERT_EQ(receiver.RecvSome(buffer.data(), buffer.size(), deadline), 1u);
    EXPECT_EQ(buffer.front(), std::byte{'x'});
}

UTEST(Socket, StartRecvEmptyBufferIsReady) {
    auto [sender, receiver] = MakeUnixSocketPair();
    auto read = receiver.StartRecv({});
    ASSERT_EQ(engine::MakeWaitAny(read).WaitUntil(Deadline::Passed()), 0u);
    EXPECT_EQ(read.Get(), 0u);
}

UTEST(Socket, WaitAnyRead) {
    const auto deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);
    TcpListener listener;
    auto sockets = listener.MakeSocketPair(deadline);

    // No data
    auto num = engine::WaitAnyFor(std::chrono::milliseconds(100), sockets.second.GetReadableBase());
    EXPECT_EQ(num, std::nullopt);

    char buf[] = {1};
    EXPECT_EQ(1, sockets.first.WriteAll(buf, sizeof(buf), deadline));

    // Data is here
    num = engine::WaitAnyFor(std::chrono::seconds(1), sockets.second.GetReadableBase());
    EXPECT_EQ(num, 0);

    // Read all data
    EXPECT_EQ(1, sockets.second.ReadAll(buf, sizeof(buf), deadline));

    // No data again
    num = engine::WaitAnyFor(std::chrono::milliseconds(100), sockets.second.GetReadableBase());
    EXPECT_EQ(num, std::nullopt);
}

UTEST(Socket, WaitAnyWrite) {
    constexpr auto kNotWritableWait = std::chrono::milliseconds{100};
    constexpr char kByte = 'x';
    const auto deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);
    auto [sender, receiver] = MakeUnixSocketPair();

    EXPECT_EQ(engine::WaitAnyUntil(deadline, sender.GetWritableBase()), 0);

    std::size_t bytes_sent = 0;
    while (const auto sent = sender.SendNoblock(&kByte, sizeof(kByte))) {
        ASSERT_EQ(*sent, sizeof(kByte));
        bytes_sent += *sent;
        ASSERT_FALSE(deadline.IsReached());
    }
    ASSERT_GT(bytes_sent, 0);

    EXPECT_EQ(engine::WaitAnyFor(kNotWritableWait, sender.GetWritableBase()), std::nullopt);
    EXPECT_EQ(engine::WaitAnyFor(kNotWritableWait, sender.GetWritableBase()), std::nullopt);

    std::string received(bytes_sent, '\0');
    ASSERT_EQ(receiver.ReadAll(received.data(), received.size(), deadline), bytes_sent);
    EXPECT_EQ(received, std::string(bytes_sent, kByte));
    EXPECT_EQ(engine::WaitAnyUntil(deadline, sender.GetWritableBase()), 0);
}

UTEST(Socket, SendAllVectorHeap) {
    const auto deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener listener;
    EXPECT_EQ("::1", listener.socket.Getsockname().PrimaryAddressString());
    EXPECT_EQ(listener.Port(), listener.socket.Getsockname().Port());

    size_t bytes_read = 0;
    auto sockets = listener.MakeSocketPair(deadline);
    auto listen_task = engine::AsyncNoTracing([&sockets, &deadline, &bytes_read] {
        std::array<char, 141> buf{};
        bytes_read = sockets.first.ReadSome(buf.data(), buf.size(), deadline);
        EXPECT_EQ(
            std::string(buf.data(), bytes_read),
            "qqwqweqwerqwertqwertyqazqqwqweqwerqwertqwertyqazqqwqweqwerqwertq"
            "wertyqazqqwqweqwerqwertqwertyqazqqwqweqwerqwertqwertyqazqqwqweqw"
            "erqwert"
        );
    });

    const auto bytes_sent = sockets.second.SendAll(
        {
            {"q", 1}, {"qw", 2}, {"qwe", 3}, {"qwer", 4}, {"qwert", 5}, {"qwerty", 6}, {"qaz", 3},
            {"q", 1}, {"qw", 2}, {"qwe", 3}, {"qwer", 4}, {"qwert", 5}, {"qwerty", 6}, {"qaz", 3},
            {"q", 1}, {"qw", 2}, {"qwe", 3}, {"qwer", 4}, {"qwert", 5}, {"qwerty", 6}, {"qaz", 3},
            {"q", 1}, {"qw", 2}, {"qwe", 3}, {"qwer", 4}, {"qwert", 5}, {"qwerty", 6}, {"qaz", 3},
            {"q", 1}, {"qw", 2}, {"qwe", 3}, {"qwer", 4}, {"qwert", 5}, {"qwerty", 6}, {"qaz", 3},
            {"q", 1}, {"qw", 2}, {"qwe", 3}, {"qwer", 4}, {"qwert", 5},
        },
        deadline
    );

    listen_task.Get();
    EXPECT_EQ(bytes_sent, bytes_read);
}

UTEST(Socket, SendAllLargeIoVec) {
    constexpr std::size_t kIovCount = IOV_MAX * 8;
    const auto deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener listener;
    auto sockets = listener.MakeSocketPair(deadline);

    std::vector<char> expected(kIovCount);
    for (std::size_t i = 0; i < kIovCount; ++i) {
        expected[i] = static_cast<char>('a' + (i % 26));
    }

    std::vector<struct iovec> iov(kIovCount);
    for (std::size_t i = 0; i < kIovCount; ++i) {
        iov[i] = {.iov_base = &expected[i], .iov_len = 1};
    }

    std::vector<char> received;
    auto listen_task = engine::AsyncNoTracing([&sockets, &deadline, &received, &expected] {
        received.assign(expected.size(), '\0');
        std::size_t total = 0;
        while (total < expected.size()) {
            const auto bytes_read = sockets.first.ReadSome(received.data() + total, expected.size() - total, deadline);
            if (bytes_read == 0) {
                break;
            }
            total += bytes_read;
        }
        EXPECT_EQ(total, expected.size());
    });

    const auto bytes_sent = sockets.second.SendAll(iov.data(), iov.size(), deadline);

    listen_task.Get();
    EXPECT_EQ(bytes_sent, expected.size());
    EXPECT_EQ(received, expected);
}

UTEST(Socket, Cancel) {
    constexpr std::size_t kWriteBufferSizeMultiplier = 16;
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);
    auto socket_pair = MakeUnixSocketPair();

    engine::SingleConsumerEvent has_started_event;
    auto check_is_cancelling = [&](const char* io_op_text, auto io_op) {
        auto io_task = engine::AsyncNoTracing([&] {
            has_started_event.Send();
            io_op();
        });
        if (!has_started_event.WaitForEvent()) {
            return ::testing::AssertionFailure() << "io_task did not start";
        }
        io_task.RequestCancel();
        try {
            io_task.Get();
        } catch (const io::IoCancelled&) {
            return ::testing::AssertionSuccess();
        } catch (const std::exception&) {
            return ::testing::AssertionFailure()
                   << "io operation " << io_op_text << " did throw something other than IoCancelled";
        }
        return ::testing::AssertionFailure() << "io operation " << io_op_text << " did not throw IoCancelled";
    };

    std::vector<char> buf(socket_pair.first.GetOption(SOL_SOCKET, SO_SNDBUF) * kWriteBufferSizeMultiplier);
    const auto start_recv = [&socket_pair, &buf, test_deadline] {
        const auto buffer = std::as_writable_bytes(std::span{buf}.first(1));
        [[maybe_unused]] const auto received = socket_pair.first.StartRecv(buffer).Get(test_deadline);
    };
    EXPECT_PRED_FORMAT1(check_is_cancelling, start_recv);
    EXPECT_PRED_FORMAT1(check_is_cancelling, [&] {
        [[maybe_unused]] auto received = socket_pair.first.RecvSome(buf.data(), 1, test_deadline);
    });
    EXPECT_PRED_FORMAT1(check_is_cancelling, [&] {
        [[maybe_unused]] auto received = socket_pair.first.RecvAll(buf.data(), 1, test_deadline);
    });
    EXPECT_PRED_FORMAT1(check_is_cancelling, [&] {
        [[maybe_unused]] auto sent = socket_pair.first.SendAll(buf.data(), buf.size(), test_deadline);
    });
    TcpListener listener;
    EXPECT_PRED_FORMAT1(check_is_cancelling, [&] {
        [[maybe_unused]] auto socket = listener.socket.Accept(test_deadline);
    });
}

UTEST(Socket, ErrorPeername) {
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener listener;
    engine::io::Socket client{listener.addr.Domain(), TcpListener::kType};
    client.Connect(listener.addr, test_deadline);
    listener.socket.Accept(test_deadline).Close();

    try {
        while (!test_deadline.IsReached()) {
            EXPECT_EQ(1, client.SendAll("1", 1, test_deadline));
        }
        FAIL() << "no exception on write to a closed socket";
    } catch (const io::IoTimeout&) {
        FAIL() << "no exception on write to a closed socket";
    } catch (const io::IoSystemError& ex) {
        const std::errc error_value{ex.Code().value()};
        EXPECT_TRUE(
            // MAC_COMPAT: can occur due to race with socket teardown in kernel.
            // We're only interested in message so no need to check further.
            error_value == std::errc::wrong_protocol_type || error_value == std::errc::broken_pipe ||
            error_value == std::errc::connection_reset || error_value == std::errc::connection_aborted
        );
        EXPECT_THAT(std::string_view{ex.what()}, testing::HasSubstr(fmt::to_string(listener.addr)));
    }
}

UTEST(Socket, DomainMismatch) {
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    UdpListener listener;

    engine::io::Socket unix_socket{engine::io::AddrDomain::kUnix, UdpListener::kType};

    UEXPECT_THROW(unix_socket.Connect(listener.addr, test_deadline), io::AddrException);
    UEXPECT_THROW(
        [[maybe_unused]] auto ret = unix_socket.SendAllTo(listener.addr, "1", 1, test_deadline),
        io::AddrException
    );
}

UTEST(Socket, DgramBound) {
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    UdpListener listener;
    EXPECT_EQ("::1", listener.socket.Getsockname().PrimaryAddressString());
    EXPECT_EQ(listener.Port(), listener.socket.Getsockname().Port());

    std::atomic<uint16_t> client_port{0};
    auto listen_task = engine::AsyncNoTracing([&] {
        auto& server = listener.socket;
        char c = 0;
        auto server_recvfrom = server.RecvSomeFrom(&c, 1, test_deadline);
        EXPECT_EQ(1, server_recvfrom.bytes_received);
        EXPECT_EQ('1', c);
        EXPECT_EQ("::1", server_recvfrom.src_addr.PrimaryAddressString());
        EXPECT_EQ(client_port, server_recvfrom.src_addr.Port());
        UEXPECT_THROW([[maybe_unused]] auto ret = server.SendAll("2", 1, test_deadline), io::IoSystemError);
        EXPECT_EQ(1, server.SendAllTo(server_recvfrom.src_addr, "2", 1, test_deadline));
        EXPECT_EQ(1, server.RecvSome(&c, 1, test_deadline));
        EXPECT_EQ('3', c);
        EXPECT_EQ(1, server.SendAllTo(server_recvfrom.src_addr, "4", 1, test_deadline));
    });

    engine::io::Socket client{listener.addr.Domain(), UdpListener::kType};
    client.Connect(listener.addr, test_deadline);
    client_port = client.Getsockname().Port();
    EXPECT_EQ(1, client.SendAll("1", 1, test_deadline));
    char c = 0;
    EXPECT_EQ(1, client.RecvSome(&c, 1, test_deadline));
    EXPECT_EQ('2', c);
    EXPECT_EQ(1, client.SendAll("3", 1, test_deadline));
    auto client_recvfrom = client.RecvSomeFrom(&c, 1, test_deadline);
    EXPECT_EQ(1, client_recvfrom.bytes_received);
    EXPECT_EQ('4', c);
    EXPECT_EQ(fmt::to_string(listener.addr), fmt::to_string(client_recvfrom.src_addr));
    listen_task.Get();
}

UTEST(Socket, DgramUnbound) {
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    UdpListener listener;
    EXPECT_EQ("::1", listener.socket.Getsockname().PrimaryAddressString());
    EXPECT_EQ(listener.Port(), listener.socket.Getsockname().Port());

    auto listen_task = engine::AsyncNoTracing([&] {
        auto& server = listener.socket;
        char c = 0;
        auto server_recvfrom = server.RecvSomeFrom(&c, 1, test_deadline);
        EXPECT_EQ(1, server_recvfrom.bytes_received);
        EXPECT_EQ('1', c);
        EXPECT_EQ("::1", server_recvfrom.src_addr.PrimaryAddressString());
        UEXPECT_THROW([[maybe_unused]] auto ret = server.SendAll("2", 1, test_deadline), io::IoSystemError);
        EXPECT_EQ(1, server.SendAllTo(server_recvfrom.src_addr, "2", 1, test_deadline));
        EXPECT_EQ(1, server.RecvSome(&c, 1, test_deadline));
        EXPECT_EQ('3', c);
        EXPECT_EQ(1, server.SendAllTo(server_recvfrom.src_addr, "4", 1, test_deadline));
    });

    engine::io::Socket client{listener.addr.Domain(), UdpListener::kType};
    UEXPECT_THROW([[maybe_unused]] auto ret = client.SendAll("1", 1, test_deadline), io::IoSystemError);
    EXPECT_EQ(1, client.SendAllTo(listener.addr, "1", 1, test_deadline));
    char c = 0;
    EXPECT_EQ(1, client.RecvSome(&c, 1, test_deadline));
    EXPECT_EQ('2', c);
    EXPECT_EQ(1, client.SendAllTo(listener.addr, "3", 1, test_deadline));
    auto client_recvfrom = client.RecvSomeFrom(&c, 1, test_deadline);
    EXPECT_EQ(1, client_recvfrom.bytes_received);
    EXPECT_EQ('4', c);
    EXPECT_EQ(fmt::to_string(listener.addr), fmt::to_string(client_recvfrom.src_addr));
    listen_task.Get();
}

UTEST_MT(Socket, ConcurrentReadWriteUdp, 2) {
    const auto deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    UdpListener listener;
    EXPECT_EQ("::1", listener.socket.Getsockname().PrimaryAddressString());
    EXPECT_EQ(listener.Port(), listener.socket.Getsockname().Port());

    /// [send self concurrent]
    // Sending and receiving data from self on the same socket
    engine::io::Socket& socket = listener.socket;
    auto read_task = engine::AsyncNoTracing([&socket, &deadline] {
        for (char expected_data = 0; expected_data <= 100; ++expected_data) {
            char c = 0;
            const auto recvfrom = socket.RecvSomeFrom(&c, 1, deadline);
            EXPECT_EQ(1, recvfrom.bytes_received);
            EXPECT_EQ(expected_data, c);
        }
    });

    const auto& addr = socket.Getsockname();
    for (char send_data = 0; send_data <= 100; ++send_data) {
        const auto bytes_sent = socket.SendAllTo(addr, &send_data, 1, deadline);
        EXPECT_EQ(bytes_sent, 1);
    }

    read_task.Get();
    /// [send self concurrent]
}

UTEST(Socket, MakeIpSocketAddress) {
    {
        auto ip_addr = io::Sockaddr::MakeIPSocketAddress("127.0.0.1");
        auto loopback_addr = io::Sockaddr::MakeIPv4LoopbackAddress();
        EXPECT_EQ(ip_addr.Port(), loopback_addr.Port());
        EXPECT_EQ(ip_addr.Domain(), loopback_addr.Domain());
        EXPECT_EQ(ip_addr.PrimaryAddressString(), loopback_addr.PrimaryAddressString());
    }

    {
        auto ip_addr = io::Sockaddr::MakeIPSocketAddress("::");
        auto addr_any = io::Sockaddr::MakeInaddrAny();
        EXPECT_EQ(ip_addr.Port(), addr_any.Port());
        EXPECT_EQ(ip_addr.Domain(), addr_any.Domain());
        EXPECT_EQ(ip_addr.PrimaryAddressString(), addr_any.PrimaryAddressString());
    }

    {
        static constexpr const char* kIpAddress = "ff02::42";
        static constexpr uint16_t kPort = 42;

        sockaddr_in6 raw_addr{};
        raw_addr.sin6_family = AF_INET6;
        raw_addr.sin6_port = htons(kPort);
        inet_pton(AF_INET6, kIpAddress, &raw_addr.sin6_addr);
        io::Sockaddr constructed_addr(&raw_addr);

        auto ip_addr = io::Sockaddr::MakeIPSocketAddress(kIpAddress);
        ip_addr.SetPort(kPort);

        EXPECT_EQ(ip_addr.Port(), constructed_addr.Port());
        EXPECT_EQ(ip_addr.Domain(), constructed_addr.Domain());
        EXPECT_EQ(ip_addr.PrimaryAddressString(), constructed_addr.PrimaryAddressString());
    }
}

UTEST(Socket, UdpIpMreqIPv4) {
    try {
        /// [multicast socket creation sample]
        static constexpr const char* kGroup = "224.0.0.42";

        auto receiver = engine::io::Socket(engine::io::AddrDomain::kInet, engine::io::SocketType::kDgram);

        auto addr = engine::io::Sockaddr::MakeIPv4InaddrAny();
        // Set a fixed port when senders need a known destination. This test uses an OS-assigned port.
        // addr.SetPort(12345);
        receiver.Bind(addr);

        engine::io::IpMreq mreq(kGroup, 0);
        engine::io::AddMembership(receiver, mreq);

        char c{};
        const auto result = receiver.ReadNoblock(&c, 1);
        /// [multicast socket creation sample]

        EXPECT_FALSE(result);  // not expecting any input
    } catch (const std::exception& e) {
        EXPECT_THAT(std::string_view{e.what()}, testing::HasSubstr("No such device"))
            << "Error not related to host support of IPv4: " << e.what();
    }
}

UTEST(Socket, UdpIpMreqIPv6) {
    static constexpr const char* kGroup = "ff02::41";

    auto receiver = engine::io::Socket(engine::io::AddrDomain::kInet6, engine::io::SocketType::kDgram);

    receiver.Bind(engine::io::Sockaddr::MakeInaddrAny());

    engine::io::IpMreq mreq(kGroup, 0);
    io::AddMembership(receiver, mreq);

    char c{};
    const auto result = receiver.ReadNoblock(&c, 1);

    EXPECT_FALSE(result);  // not expecting any input
}

UTEST_MT(Socket, UdpIpMreqMultipleReceiversIPv6, 3) {
    const auto deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    static constexpr const char* kGroup = "ff02::42";
    static constexpr int packets_count = 3;

    auto multiaddr = engine::io::Sockaddr::MakeIPSocketAddress(kGroup);
    io::IpMreq mreq(kGroup, 0);

    std::vector<engine::TaskWithResult<void>> tasks;
    std::vector<std::shared_ptr<io::Socket>> receivers;
    for (int i = 0; i < 2; ++i) {
        const auto& receiver =
            receivers.emplace_back(std::make_shared<io::Socket>(io::AddrDomain::kInet6, io::SocketType::kDgram));

        auto any = engine::io::Sockaddr::MakeInaddrAny();
        any.SetPort(multiaddr.Port());
        receiver->Bind(any);
        // The first receiver binds port 0 and keeps the assigned port open for the second.
        multiaddr.SetPort(receiver->Getsockname().Port());
        io::AddMembership(*receiver, mreq);

        tasks.push_back(engine::AsyncNoTracing([receiver, deadline] {
            char c{};
            for (int packet_idx = 0; packet_idx < packets_count; ++packet_idx) {
                const auto result = receiver->RecvSomeFrom(&c, 1, deadline);
                EXPECT_EQ(result.bytes_received, 1);
                EXPECT_EQ(c, 'a' + packet_idx);
            }
        }));
    }

    io::Socket sender{io::AddrDomain::kInet6, io::SocketType::kDgram};
    for (int packet_idx = 0; packet_idx < packets_count; ++packet_idx) {
        const char data = 'a' + packet_idx;
        EXPECT_EQ(sender.SendAllTo(multiaddr, &data, 1, deadline), 1);
    }

    for (auto& t : tasks) {
        t.Get();
    }
    tasks.clear();

    for (int i = 0; i < 2; ++i) {
        const auto& receiver = receivers[i];
        io::DropMembership(*receiver, mreq);

        tasks.push_back(engine::AsyncNoTracing([receiver] {
            auto short_deadline = Deadline::FromDuration(std::chrono::milliseconds(300));
            char c{};
            const auto result = receiver->RecvSomeFrom(&c, 1, short_deadline);
            EXPECT_EQ(result.bytes_received, 0);
        }));
    }

    char data = 'x';
    EXPECT_EQ(sender.SendAllTo(multiaddr, &data, 1, deadline), 1);
    for (auto& t : tasks) {
        UEXPECT_THROW(t.Get(), io::IoTimeout);
    }
}

UTEST(Socket, WriteALot) {
    const auto deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    UdpListener listener;
    EXPECT_EQ("::1", listener.socket.Getsockname().PrimaryAddressString());
    EXPECT_EQ(listener.Port(), listener.socket.Getsockname().Port());
    const std::size_t payload_size = 900;
    const std::size_t repetitions = 1000;

    std::string data(payload_size, '!');
    engine::io::Socket& socket = listener.socket;
    const auto& addr = socket.Getsockname();

    // Attempt to provoke EWOULDBLOCK on send
    for (std::size_t i = 0; i < repetitions; ++i) {
        const auto bytes_sent = socket.SendAllTo(addr, data.data(), payload_size, deadline);
        EXPECT_EQ(bytes_sent, payload_size);
    }
}

USERVER_NAMESPACE_END
