#include <userver/utest/utest.hpp>

#include <gmock/gmock.h>

#include <userver/dynamic_config/storage_mock.hpp>
#include <userver/dynamic_config/test_helpers.hpp>
#include <userver/engine/async.hpp>
#include <userver/engine/single_consumer_event.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/utest/log_capture_fixture.hpp>
#include <userver/utest/port_reservation.hpp>

#include <userver/ugrpc/client/client_factory.hpp>
#include <userver/ugrpc/client/exceptions.hpp>
#include <userver/ugrpc/client/impl/completion_queue_pool.hpp>
#include <userver/ugrpc/server/exceptions.hpp>
#include <userver/ugrpc/server/server.hpp>
#include <userver/ugrpc/tests/standalone_client.hpp>

#include <tests/unit_test_client.usrv.pb.hpp>
#include <tests/unit_test_service.usrv.pb.hpp>
#include <userver/ugrpc/tests/service_fixtures.hpp>

using namespace std::chrono_literals;

USERVER_NAMESPACE_BEGIN

namespace {

class UnitTestServiceCancelEcho final : public sample::ugrpc::UnitTestServiceBase {
public:
    ChatResult Chat(CallContext& /*context*/, ChatReaderWriter& stream) override {
        sample::ugrpc::StreamGreetingRequest request;

        {
            sample::ugrpc::StreamGreetingResponse response{};
            EXPECT_TRUE(stream.Read(request));
            UEXPECT_NO_THROW(stream.Write(std::move(response)));
        }
        {
            sample::ugrpc::StreamGreetingResponse response{};
            EXPECT_FALSE(stream.Read(request));
            UEXPECT_THROW(stream.Write(std::move(response)), ugrpc::server::RpcInterruptedError);
        }
        return grpc::Status::OK;
    }
};

}  // namespace

using GrpcCancel =
    ugrpc::tests::ServiceWithClientFixture<UnitTestServiceCancelEcho, sample::ugrpc::UnitTestServiceClient>;

UTEST_F(GrpcCancel, TryCancel) {
    for (int i = 0; i < 2; ++i) {
        auto call = GetClient().Chat();

        EXPECT_TRUE(call.Write({}));
        sample::ugrpc::StreamGreetingResponse response;
        EXPECT_TRUE(call.Read(response));

        // Drop 'call' without finishing. After this the server side should
        // immediately receive RpcInterruptedError. The connection should not be
        // closed.
    }
}

namespace {

class UnitTestServiceCancelEchoInf final : public sample::ugrpc::UnitTestServiceBase {
public:
    ChatResult Chat(CallContext& /*context*/, ChatReaderWriter& stream) override {
        for (;;) {
            sample::ugrpc::StreamGreetingRequest request;
            if (!stream.Read(request)) {
                return grpc::Status::OK;
            }
            sample::ugrpc::StreamGreetingResponse response{};
            stream.Write(std::move(response));
            return grpc::Status::OK;
        }
    }
};

}  // namespace

using GrpcCancelDeadline =
    ugrpc::tests::ServiceWithClientFixture<UnitTestServiceCancelEchoInf, sample::ugrpc::UnitTestServiceClient>;

UTEST_F_MT(GrpcCancelDeadline, TryCancel, 2) {
    ugrpc::client::CallOptions call_options;
    call_options.SetTimeout(500ms);
    bool deadline_exception_caught = false;
    try {
        auto call = GetClient().Chat(std::move(call_options));
        for (;;) {
            if (!call.Write({})) {
                return;
            }
            sample::ugrpc::StreamGreetingResponse response;
            if (!call.Read(response)) {
                return;
            }
        }
    } catch (const ugrpc::client::DeadlineExceededError&) {
        deadline_exception_caught = true;
    } catch (const ugrpc::client::RpcInterruptedError&) {
        FAIL() << "RpcInterruptedError should not be thrown for deadline exceeded cases";
    }

    EXPECT_TRUE(deadline_exception_caught) << "DeadlineExceededError should have been thrown";
}

namespace {

class UnitTestServiceCancelEchoInfWrites final : public sample::ugrpc::UnitTestServiceBase {
public:
    ChatResult Chat(CallContext& /*context*/, ChatReaderWriter& stream) override {
        sample::ugrpc::StreamGreetingRequest request;
        EXPECT_TRUE(stream.Read(request));

        for (;;) {
            stream.Write(sample::ugrpc::StreamGreetingResponse{});
        }

        return grpc::Status::OK;
    }
};

}  // namespace

using GrpcCancelWritesDone =
    ugrpc::tests::ServiceWithClientFixture<UnitTestServiceCancelEchoInfWrites, sample::ugrpc::UnitTestServiceClient>;

UTEST_F_MT(GrpcCancelWritesDone, TryCancel, 2) {
    ugrpc::client::CallOptions call_options;
    call_options.SetTimeout(500ms);
    auto call = GetClient().Chat(std::move(call_options));
    const auto is_written = call.Write({});
    if (!is_written) {
        // The call of Write() is failed, so we have to finish the test
        // This case is very rare when the deadline has already expired
        return;
    }
    EXPECT_TRUE(call.WritesDone());

    try {
        for (;;) {
            sample::ugrpc::StreamGreetingResponse response;
            if (!call.Read(response)) {
                return;
            }
        }
    } catch (const ugrpc::client::DeadlineExceededError&) {
    }
}

namespace {

class UnitTestServiceCancelEchoNoSecondWrite final : public sample::ugrpc::UnitTestServiceBase {
public:
    ChatResult Chat(CallContext& /*context*/, ChatReaderWriter& stream) override {
        sample::ugrpc::StreamGreetingRequest request;
        EXPECT_TRUE(stream.Read(request));

        stream.Write(sample::ugrpc::StreamGreetingResponse{});
        return grpc::Status::OK;
    }
};

}  // namespace

using GrpcCancelAfterRead = ugrpc::tests::ServiceWithClientFixture<
    UnitTestServiceCancelEchoNoSecondWrite,
    sample::ugrpc::UnitTestServiceClient>;

UTEST_F_MT(GrpcCancelAfterRead, TryCancel, 2) {
    ugrpc::client::CallOptions call_options;
    call_options.SetTimeout(1000ms);
    auto call = GetClient().Chat(std::move(call_options));
    EXPECT_TRUE(call.Write({}));

    sample::ugrpc::StreamGreetingResponse response;
    EXPECT_TRUE(call.Read(response));
    EXPECT_FALSE(call.Read(response));
}

namespace {

class UnitTestServiceEcho final : public sample::ugrpc::UnitTestServiceBase {
public:
    ChatResult Chat(CallContext& /*context*/, ChatReaderWriter& stream) override {
        sample::ugrpc::StreamGreetingRequest request;
        while (stream.Read(request)) {
            sample::ugrpc::StreamGreetingResponse response;
            response.set_name(request.name());
            response.set_number(request.number());
            stream.Write(std::move(response));
        }
        return grpc::Status::OK;
    }
};

using GrpcServerEcho =
    ugrpc::tests::ServiceWithClientFixture<UnitTestServiceEcho, sample::ugrpc::UnitTestServiceClient>;

}  // namespace

UTEST_F_MT(GrpcServerEcho, DestroyServerDuringRequest, 2) {
    auto call = GetClient().Chat();
    EXPECT_TRUE(call.Write({}));

    sample::ugrpc::StreamGreetingResponse response;
    EXPECT_TRUE(call.Read(response));

    auto complete_rpc = engine::AsyncNoTracing([&] {
        // Make sure that 'server.StopServing()' call starts
        engine::SleepFor(50ms);

        // The server should wait for the ongoing RPC to complete
        EXPECT_TRUE(call.Write({}));
        UEXPECT_NO_THROW(EXPECT_TRUE(call.Read(response)));
        EXPECT_TRUE(call.WritesDone());
        UEXPECT_NO_THROW(EXPECT_FALSE(call.Read(response)));
    });

    GetServer().StopServing(engine::Deadline::FromDuration(utest::kMaxTestWaitTime));
    complete_rpc.Get();
}

UTEST(GrpcServer, DeadlineAffectsWaitForReady) {
    const utest::PortReservation reservation{{.ip_version = utest::PortReservation::IpVersion::kV6}};
    ugrpc::tests::StandaloneClientFactory client_factory;

    auto client = client_factory.MakeClient<
        sample::ugrpc::UnitTestServiceClient>(ugrpc::tests::MakeIpv6Endpoint(reservation.GetPort()));

    ugrpc::client::CallOptions call_options;
    call_options.SetTimeout(100ms);
    call_options.SetClientContextFactory([] {
        auto client_context = std::make_unique<grpc::ClientContext>();
        client_context->set_wait_for_ready(true);
        return client_context;
    });

    auto long_deadline = engine::Deadline::FromDuration(100ms + 1s);
    UEXPECT_THROW(client.SayHello({}, std::move(call_options)), ugrpc::client::DeadlineExceededError);
    EXPECT_FALSE(long_deadline.IsReached());
}

namespace {

class UnitTestServiceCancelHello final : public sample::ugrpc::UnitTestServiceBase {
public:
    UnitTestServiceCancelHello() = default;

    SayHelloResult SayHello(CallContext& /*context*/, sample::ugrpc::GreetingRequest&& /*request*/) override {
        sample::ugrpc::GreetingResponse response;

        // Wait until cancelled.
        const bool success = wait_event_.WaitForEvent();
        EXPECT_FALSE(success);
        EXPECT_TRUE(engine::current_task::ShouldCancel());

        finish_event_.Send();

        return response;
    }

    auto& GetWaitEvent() { return wait_event_; }
    auto& GetFinishEvent() { return finish_event_; }

private:
    engine::SingleConsumerEvent wait_event_;
    engine::SingleConsumerEvent finish_event_;
};

}  // namespace

using GrpcCancelByClient =
    ugrpc::tests::ServiceWithClientFixture<UnitTestServiceCancelHello, sample::ugrpc::UnitTestServiceClient>;

UTEST_F_MT(GrpcCancelByClient, CancelByClient, 3) {
    ugrpc::client::CallOptions call_options;
    call_options.SetTimeout(500ms);
    call_options.SetClientContextFactory([] {
        auto client_context = std::make_unique<grpc::ClientContext>();
        client_context->set_wait_for_ready(true);
        return client_context;
    });

    UEXPECT_THROW(GetClient().SayHello({}, std::move(call_options)), ugrpc::client::BaseError);

    ASSERT_TRUE(GetService().GetFinishEvent().WaitForEventFor(std::chrono::seconds{5}));
}

UTEST_F_MT(GrpcCancelByClient, CancelByClientNoReadyWait, 3) {
    ugrpc::client::CallOptions call_options;
    call_options.SetTimeout(500ms);
    UEXPECT_THROW(GetClient().SayHello({}, std::move(call_options)), ugrpc::client::BaseError);

    ASSERT_TRUE(GetService().GetFinishEvent().WaitForEventFor(std::chrono::seconds{5}));
}

namespace {

class UnitTestServiceCancelSleep final : public sample::ugrpc::UnitTestServiceBase {
public:
    SayHelloResult SayHello(CallContext& /*context*/, sample::ugrpc::GreetingRequest&& /*request*/) override {
        engine::SleepFor(std::chrono::seconds(1));
        sample::ugrpc::GreetingResponse response{};
        return response;
    }
};

}  // namespace

/// [Sample of LogCaptureFixture]
using GrpcCancelSleep = utest::LogCaptureFixture<
    ugrpc::tests::ServiceWithClientFixture<UnitTestServiceCancelSleep, sample::ugrpc::UnitTestServiceClient>>;

UTEST_F(GrpcCancelSleep, CancelByTimeoutLogging) {
    ugrpc::client::CallOptions call_options;
    call_options.SetTimeout(std::chrono::milliseconds(500));
    UEXPECT_THROW(GetClient().SayHello({}, std::move(call_options)), ugrpc::client::DeadlineExceededError);

    // Make sure server logs are written.
    GetServer().StopServing();

    // Check logs via utest::LogCaptureFixture :
    EXPECT_THAT(GetLogCapture().Filter("", {{"error_msg", "Call is interrupted"}}), testing::SizeIs(1))
        << GetLogCapture().GetAll();
}
/// [Sample of LogCaptureFixture]

namespace {

class UnitTestServiceCancelError final : public sample::ugrpc::UnitTestServiceBase {
public:
    ChatResult Chat(CallContext&, ChatReaderWriter&) override {
        chat_started_.Send();

        engine::SingleConsumerEvent wait_for_cancel;
        EXPECT_EQ(
            wait_for_cancel.WaitUntil(engine::Deadline::FromDuration(utest::kMaxTestWaitTime)),
            engine::FutureStatus::kCancelled
        );
        throw std::runtime_error("Some error");
    }

    bool WaitForChatStart() { return chat_started_.WaitForEventFor(utest::kMaxTestWaitTime); }

private:
    engine::SingleConsumerEvent chat_started_;
};

}  // namespace

using GrpcCancelError = utest::LogCaptureFixture<
    ugrpc::tests::ServiceWithClientFixture<UnitTestServiceCancelError, sample::ugrpc::UnitTestServiceClient>>;

UTEST_F(GrpcCancelError, CancelByError) {
    constexpr std::string_view kAbandoned = "abandoned-error";
    constexpr std::string_view kCancelled = "cancelled";

    const auto get_metric = [this](std::string_view name, std::vector<utils::statistics::Label> labels = {}) {
        const auto stats = GetStatistics("grpc.client.total", labels);
        return stats.SingleMetric(std::string{name}).AsRate();
    };

    {
        auto call = GetClient().Chat();

        EXPECT_EQ(get_metric(kAbandoned), 0);
        EXPECT_EQ(get_metric(kCancelled), 0);
        EXPECT_EQ(get_metric("status", {{"grpc_code", "OK"}}), 0);
        EXPECT_FALSE(GetStatistics("grpc.client.total", {{"grpc_code", "CANCELLED"}}).SingleMetricOptional("status"));
        EXPECT_EQ(get_metric("status", {{"grpc_code", "UNKNOWN"}}), 0);

        ASSERT_TRUE(GetService().WaitForChatStart()) << "The server did not enter Chat before the test deadline";
    }

    // Make sure server logs are written.
    GetServer().StopServing();

    // implicit finish is a abandoned-error.
    EXPECT_EQ(get_metric(kAbandoned), 1);
    EXPECT_FALSE(GetStatistics("grpc.client.total", {{"grpc_code", "CANCELLED"}}).SingleMetricOptional("status"));

    EXPECT_EQ(get_metric(kCancelled), 0);
    EXPECT_EQ(get_metric("status", {{"grpc_code", "OK"}}), 0);
    EXPECT_EQ(get_metric("status", {{"grpc_code", "UNKNOWN"}}), 0);

    ASSERT_THAT(
        GetLogCapture()
            .Filter("Uncaught exception in 'sample.ugrpc.UnitTestService/Chat': Some error "
                    "(std::runtime_error)"),
        testing::SizeIs(1)
    ) << GetLogCapture().GetAll();

    ASSERT_THAT(GetLogCapture().Filter("", {{"error_msg", "Call is interrupted"}}), testing::SizeIs(1))
        << GetLogCapture().GetAll();
}

USERVER_NAMESPACE_END
