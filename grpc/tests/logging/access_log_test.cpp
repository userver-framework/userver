#include <userver/utest/utest.hpp>

#include <ugrpc/server/middlewares/access_log/middleware.hpp>
#include <userver/logging/access_tskv_log_extra.hpp>
#include <userver/logging/impl/access_tskv_log_extra_registry.hpp>
#include <userver/ugrpc/server/middlewares/access_log/log_extra.hpp>
#include <userver/utest/log_capture_fixture.hpp>
#include <userver/utils/regex.hpp>

#include <tests/unit_test_client.usrv.pb.hpp>
#include <tests/unit_test_service.usrv.pb.hpp>
#include <userver/ugrpc/tests/service_fixtures.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

constexpr std::string_view kBaseTskvPattern =
    R"(tskv\t)"
    R"(timestamp=\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\t)"
    R"(timezone=[-+]\d{2}\d{2}\t)"
    R"(user_agent=.+\t)"
    R"(ip=[.0-9a-f:\[\]]+\:[0-9]+\t)"
    R"(x_real_ip=[.0-9a-f:\[\]]+\:[0-9]+\t)"
    R"(request=[a-zA-Z./0-9]+\t)"
    R"(request_time=\d+\.\d+\t)"
    R"(upstream_response_time=\d+\.\d+\t)"
    R"(grpc_status=\d+\t)"
    R"(grpc_status_code=[A-Z_]+)";

class UnitTestService final : public sample::ugrpc::UnitTestServiceBase {
public:
    SayHelloResult SayHello(CallContext& /*context*/, sample::ugrpc::GreetingRequest&& request) override {
        sample::ugrpc::GreetingResponse response;
        response.set_name("Hello " + request.name());
        return response;
    }
};

class RegisteredTagsMiddleware final : public ugrpc::server::MiddlewareBase {
public:
    explicit RegisteredTagsMiddleware(const logging::impl::AccessTskvLogExtraRegistry& registry)
        : session_id_(registry.GetFieldKey("session_id")),
          client_id_(registry.GetFieldKey("client_id")),
          tenant_id_(registry.GetFieldKey("tenant_id")),
          unknown_(registry.GetFieldKey("unknown_tag"))
    {}

    void OnCallStart(ugrpc::server::MiddlewareCallContext& context) const override {
        /// [grpc access tskv log field]
        ugrpc::server::middlewares::access_log::SetAdditionalLogKeys(
            context,
            {{session_id_, "abc\tdef"}, {client_id_, "sample-client"}}
        );
        /// [grpc access tskv log field]
        auto& extra = ugrpc::server::middlewares::access_log::GetAccessTskvLogExtra(context);
        extra.AddField(tenant_id_, "sample-tenant");
        extra.AddField(session_id_, "duplicate");
        extra.AddField(unknown_, "unknown");
    }

private:
    logging::AccessTskvLogKey session_id_;
    logging::AccessTskvLogKey client_id_;
    logging::AccessTskvLogKey tenant_id_;
    logging::AccessTskvLogKey unknown_;
};

class GrpcAccessLog : public ugrpc::tests::ServiceFixtureBase {
protected:
    ~GrpcAccessLog() override { StopServer(); }

    std::string CallAndGetAccessLog(ugrpc::server::Middlewares middlewares = {}) {
        ugrpc::server::middlewares::access_log::Settings settings{
            .access_tskv_logger = access_logger_.GetLogger(),
            .access_tskv_registry = registry_,
        };
        middlewares.insert(
            middlewares.begin(),
            std::make_shared<ugrpc::server::middlewares::access_log::Middleware>(std::move(settings))
        );
        SetServerMiddlewares(std::move(middlewares));
        RegisterService(service_);
        StartServer();

        auto client = MakeClient<sample::ugrpc::UnitTestServiceClient>();
        sample::ugrpc::GreetingRequest request;
        request.set_name("userver");
        static_cast<void>(client.SayHello(request));
        GetServer().StopServing();

        return GetSingleLog(access_logger_.GetAll()).GetLogRaw();
    }

    const logging::impl::AccessTskvLogExtraRegistry registry_{
        {{.field_name = "session_id"}, {.field_name = "client_id"}, {.field_name = "tenant_id"}}
    };

private:
    utest::LogCaptureLogger access_logger_{logging::Format::kRaw};
    UnitTestService service_;
};

}  // namespace

UTEST_F(GrpcAccessLog, WritesConfiguredDefaults) {
    const auto log = CallAndGetAccessLog();
    const utils::regex expected{std::string{kBaseTskvPattern} + R"(\tsession_id=-\tclient_id=-\ttenant_id=-\n)"};
    EXPECT_TRUE(utils::regex_match(log, expected)) << log;
}

UTEST_F(GrpcAccessLog, WritesRegisteredFields) {
    const auto log = CallAndGetAccessLog({std::make_shared<RegisteredTagsMiddleware>(registry_)});
    const utils::regex expected{
        std::string{kBaseTskvPattern} + R"(\tsession_id=abc\\tdef\tclient_id=sample-client\ttenant_id=sample-tenant\n)"
    };
    EXPECT_TRUE(utils::regex_match(log, expected)) << log;
}

USERVER_NAMESPACE_END
