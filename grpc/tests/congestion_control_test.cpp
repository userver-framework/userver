#include <userver/utest/utest.hpp>

#include <memory>
#include <optional>
#include <utility>

#include <gmock/gmock.h>

#include <ugrpc/server/middlewares/congestion_control/middleware.hpp>
#include <userver/ugrpc/impl/to_string.hpp>
#include <userver/ugrpc/server/middlewares/congestion_control/reject_info.hpp>
#include <userver/ugrpc/tests/service_fixtures.hpp>
#include <userver/utils/algo.hpp>

#include <ugrpc/impl/rpc_metadata.hpp>

#include <tests/server_middleware_base_gmock.hpp>
#include <tests/unit_test_client.usrv.pb.hpp>
#include <tests/unit_test_service.usrv.pb.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

class UnitTestService final : public sample::ugrpc::UnitTestServiceBase {
public:
    SayHelloResult SayHello(CallContext& /*context*/, sample::ugrpc::GreetingRequest&& request) override {
        sample::ugrpc::GreetingResponse response;
        response.set_name("Hello " + request.name());
        return response;
    }
};

class CongestionControlTest
    : public ugrpc::tests::ServiceWithClientFixture<UnitTestService, sample::ugrpc::UnitTestServiceClient> {
    using MiddlewareMock = testing::NiceMock<tests::server::ServerMiddlewareBaseMock>;

public:
    explicit CongestionControlTest(std::shared_ptr<MiddlewareMock> observer = std::make_shared<MiddlewareMock>())
        : ugrpc::tests::ServiceWithClientFixture<
              UnitTestService,
              sample::ugrpc::UnitTestServiceClient>({.server_middlewares = {MakeMiddleware(), observer}}),
          observer_(std::move(observer))
    {}

protected:
    const std::shared_ptr<MiddlewareMock> observer_;

private:
    static std::shared_ptr<ugrpc::server::middlewares::congestion_control::Middleware> MakeMiddleware() {
        std::shared_ptr<utils::TokenBucket>
            rate_limit = std::make_shared<utils::TokenBucket>(utils::TokenBucket::MakeUnbounded());
        rate_limit->SetMaxSize(0);
        return std::make_shared<ugrpc::server::middlewares::congestion_control::Middleware>(
            ugrpc::server::middlewares::congestion_control::Settings{},
            rate_limit
        );
    }
};

class CongestionControlCustomCodeTest
    : public ugrpc::tests::ServiceWithClientFixture<UnitTestService, sample::ugrpc::UnitTestServiceClient> {
public:
    CongestionControlCustomCodeTest()
        : ugrpc::tests::ServiceWithClientFixture<
              UnitTestService,
              sample::ugrpc::UnitTestServiceClient>({.server_middlewares = {MakeMiddleware()}})
    {}

private:
    std::shared_ptr<ugrpc::server::middlewares::congestion_control::Middleware> MakeMiddleware() {
        std::shared_ptr<utils::TokenBucket>
            rate_limit = std::make_shared<utils::TokenBucket>(utils::TokenBucket::MakeUnbounded());
        rate_limit->SetMaxSize(0);
        return std::make_shared<ugrpc::server::middlewares::congestion_control::Middleware>(
            ugrpc::server::middlewares::congestion_control::Settings{grpc::StatusCode::INTERNAL},
            rate_limit
        );
    }
};

}  // namespace

UTEST_F(CongestionControlTest, Basic) {
    EXPECT_CALL(*observer_, PostCallFinish)
        .WillOnce([](ugrpc::server::MiddlewareCallContext& context, const std::optional<grpc::Status>&) {
            const auto* reject_info =
                context.GetStorageContext().GetOptional(ugrpc::server::middlewares::congestion_control::kRejectInfoTag);
            ASSERT_NE(reject_info, nullptr);
            EXPECT_EQ(reject_info->limiter, ugrpc::impl::ToString(ugrpc::impl::kHostname));
            EXPECT_EQ(reject_info->reason, ugrpc::impl::ToString(ugrpc::impl::kCongestionControlRatelimitReason));
        });

    sample::ugrpc::GreetingRequest out;
    out.set_name("userver");
    auto future = GetClient().AsyncSayHello(out);

    UEXPECT_THROW(future.Get(), ugrpc::client::ResourceExhaustedError);
    GetServer().StopServing();

    const auto& metadata = future.GetContext().GetClientContext().GetServerTrailingMetadata();
    ASSERT_EQ(
        ugrpc::impl::kCongestionControlRatelimitReason,
        utils::FindOrDefault(metadata, ugrpc::impl::kXYaTaxiRatelimitReason)
    );
}

UTEST_F(CongestionControlCustomCodeTest, CustomCode) {
    sample::ugrpc::GreetingRequest out;
    out.set_name("userver");
    auto future = GetClient().AsyncSayHello(out);

    UEXPECT_THROW(future.Get(), ugrpc::client::InternalError);

    const auto& metadata = future.GetContext().GetClientContext().GetServerTrailingMetadata();
    ASSERT_EQ(
        ugrpc::impl::kCongestionControlRatelimitReason,
        utils::FindOrDefault(metadata, ugrpc::impl::kXYaTaxiRatelimitReason)
    );
}

USERVER_NAMESPACE_END
