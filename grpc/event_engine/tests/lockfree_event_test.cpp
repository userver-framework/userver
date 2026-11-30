#include <ugrpc/impl/event_engine/lockfree_event.hpp>

#include <atomic>
#include <barrier>
#include <thread>

#include <userver/engine/single_consumer_event.hpp>
#include <userver/engine/task/current_task.hpp>
#include <userver/utest/utest.hpp>

#include <ugrpc/impl/event_engine/executor.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::impl::event_engine {
namespace {

struct EventFixture {
    Executor executor{engine::current_task::GetTaskProcessor()};
    std::atomic<int> calls{0};
    y_absl::Status last_status;
    engine::SingleConsumerEvent called;
    PosixEngineClosure closure{[this](y_absl::Status status) {
        last_status = std::move(status);
        ++calls;
        called.Send();
    }};
    LockfreeEvent event{executor};

    EventFixture() { event.InitEvent(); }
    ~EventFixture() {
        event.SetShutdown(y_absl::CancelledError("test cleanup"));
        event.DestroyEvent();
        executor.Quiesce();
    }

    void WaitForCalls(int expected) {
        while (calls < expected) {
            ASSERT_TRUE(called.WaitForEventFor(utest::kMaxTestWaitTime));
        }
    }
};

UTEST(GrpcEventEngineReadiness, ReadyBeforeAndAfterRegistration) {
    EventFixture f;
    f.event.SetReady();
    f.event.NotifyOn(&f.closure);
    f.WaitForCalls(1);
    EXPECT_TRUE(f.last_status.ok());
    f.event.NotifyOn(&f.closure);
    EXPECT_EQ(f.calls, 1);
    f.event.SetReady();
    f.WaitForCalls(2);
    EXPECT_TRUE(f.last_status.ok());
}

UTEST(GrpcEventEngineReadiness, ClosureRunsOnTheExecutorAfterTheSchedulingCallReturns) {
    EventFixture f;
    f.event.SetReady();
    f.event.NotifyOn(&f.closure);
    EXPECT_EQ(f.calls, 0) << "NotifyOn after SetReady";
    f.WaitForCalls(1);

    f.event.NotifyOn(&f.closure);
    f.event.SetReady();
    EXPECT_EQ(f.calls, 1) << "SetReady with a pending closure";
    f.WaitForCalls(2);

    f.event.NotifyOn(&f.closure);
    f.event.SetShutdown(y_absl::CancelledError("shutdown"));
    EXPECT_EQ(f.calls, 2) << "SetShutdown with a pending closure";
    f.WaitForCalls(3);

    f.event.NotifyOn(&f.closure);
    EXPECT_EQ(f.calls, 3) << "NotifyOn after SetShutdown";
    f.WaitForCalls(4);
}

UTEST(GrpcEventEngineReadiness, ShutdownCompletesPendingAndFutureWaitersWithTheFirstError) {
    EventFixture f;
    f.event.NotifyOn(&f.closure);
    const auto error = y_absl::UnavailableError("closed by owner");
    EXPECT_TRUE(f.event.SetShutdown(error));
    EXPECT_TRUE(f.event.IsShutdown());
    f.WaitForCalls(1);
    EXPECT_EQ(f.last_status, error);
    EXPECT_FALSE(f.event.SetShutdown(y_absl::CancelledError("second shutdown")));
    f.event.SetReady();
    f.event.NotifyOn(&f.closure);
    f.WaitForCalls(2);
    EXPECT_EQ(f.last_status, error);
    f.executor.Quiesce();
    EXPECT_EQ(f.calls, 2);
}

UTEST(GrpcEventEngineReadiness, RegistrationReadinessAndShutdownRaceCompleteExactlyOnce) {
    for (int iteration = 0; iteration < 256; ++iteration) {
        EventFixture f;
        std::barrier start{3};
        std::jthread notify([&] {
            start.arrive_and_wait();
            f.event.NotifyOn(&f.closure);
        });
        std::jthread ready([&] {
            start.arrive_and_wait();
            f.event.SetReady();
        });
        start.arrive_and_wait();
        EXPECT_TRUE(f.event.SetShutdown(y_absl::CancelledError("race shutdown")));
        notify.join();
        ready.join();
        f.executor.Quiesce();
        EXPECT_EQ(f.calls, 1) << iteration;
        EXPECT_TRUE(f.last_status.ok() || y_absl::IsCancelled(f.last_status));
        EXPECT_TRUE(f.event.IsShutdown());
    }
}

}  // namespace
}  // namespace ugrpc::impl::event_engine

USERVER_NAMESPACE_END
