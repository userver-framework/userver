#include <chrono>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>

#include <grpcpp/generic/async_generic_service.h>
#include <grpcpp/security/auth_context.h>
#include <grpcpp/server_builder.h>
#include <grpcpp/server_context.h>
#include <grpcpp/support/byte_buffer.h>
#include <grpcpp/support/status.h>

#include <userver/engine/deadline.hpp>
#include <userver/engine/single_consumer_event.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/engine/task/cancel.hpp>
#include <userver/engine/task/current_task.hpp>
#include <userver/tracing/span.hpp>
#include <userver/ugrpc/byte_buffer_utils.hpp>
#include <userver/ugrpc/client/call_options.hpp>
#include <userver/ugrpc/client/exceptions.hpp>
#include <userver/ugrpc/server/generic_service_base.hpp>
#include <userver/ugrpc/server/impl/context_allocator.hpp>
#include <userver/ugrpc/server/middlewares/base.hpp>
#include <userver/ugrpc/server/storage_context.hpp>
#include <userver/ugrpc/tests/service_fixtures.hpp>
#include <userver/utest/utest.hpp>
#include <userver/utils/algo.hpp>
#include <userver/utils/any_storage.hpp>

#include <tests/unit_test_client.usrv.pb.hpp>
#include <tests/unit_test_service.usrv.pb.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

constexpr char kMetadataKey[] = "context-lifetime";
constexpr char kMetadataValue[] = "available-after-post-call-finish";
constexpr char kErrorRequest[] = "error";
constexpr char kCancelBeforeFinishMetadata[] = "cancel-before-finish";
constexpr char kEnabledMetadataValue[] = "1";
constexpr int kCallDataValue = 42;
const grpc::Status kAcceptanceErrorStatus{grpc::StatusCode::PERMISSION_DENIED, "Rejected in PreCallStart"};
const utils::AnyStorageDataTag<ugrpc::server::StorageContext, std::shared_ptr<int>> kCallData;

struct ContextLifetimeState final {
    engine::SingleConsumerEvent grpc_released;
    engine::SingleConsumerEvent finish_hook_entered;
    engine::SingleConsumerEvent post_call_finish_hook_entered;
    std::weak_ptr<const grpc::AuthContext> auth_context;
    std::weak_ptr<int> call_data;
    std::chrono::steady_clock::time_point accept_time;
    std::optional<grpc::Status> finish_status;
    std::optional<grpc::Status> post_call_finish_status;
    bool start_hook_called{false};
    bool post_call_finish_hook_called{false};
};

class NotifyingContextAllocator final : public grpc::ContextAllocator {
public:
    explicit NotifyingContextAllocator(std::shared_ptr<ContextLifetimeState> state)
        : state_(std::move(state))
    {}

    grpc::CallbackServerContext* NewCallbackServerContext() override { return allocator_.NewCallbackServerContext(); }

    grpc::GenericCallbackServerContext* NewGenericCallbackServerContext() override {
        return allocator_.NewGenericCallbackServerContext();
    }

    void Release(grpc::CallbackServerContext* context) override {
        allocator_.Release(context);
        state_->grpc_released.Send();
    }

    void Release(grpc::GenericCallbackServerContext* context) override {
        allocator_.Release(context);
        state_->grpc_released.Send();
    }

private:
    ugrpc::server::impl::ContextAllocator allocator_;
    const std::shared_ptr<ContextLifetimeState> state_;
};

class ContextLifetimeMiddleware final : public ugrpc::server::MiddlewareBase {
public:
    explicit ContextLifetimeMiddleware(std::shared_ptr<ContextLifetimeState> state)
        : state_(std::move(state))
    {}

    void PreCallStart(ugrpc::server::MiddlewareCallContext& context) const override {
        EXPECT_FALSE(engine::current_task::IsTaskProcessorThread());
        EXPECT_FALSE(context.GetOptionalSpan());
        UEXPECT_NO_THROW(context.GetInitialDynamicConfig());
        state_->accept_time = context.GetCallAcceptTime();
        EXPECT_NE(state_->accept_time, std::chrono::steady_clock::time_point{});
        EXPECT_LE(state_->accept_time, std::chrono::steady_clock::now());
        state_->call_data = context.GetStorageContext().Emplace(kCallData, std::make_shared<int>(kCallDataValue));
        // Only ServerContext retains the AuthContext wrapper, so a weak reference observes its destruction.
        state_->auth_context = context.GetServerContext().auth_context();
        ASSERT_FALSE(state_->auth_context.expired());
    }

    void OnCallStart(ugrpc::server::MiddlewareCallContext& context) const override {
        state_->start_hook_called = true;
        const auto span = context.GetOptionalSpan();
        ASSERT_TRUE(span);
        EXPECT_EQ(&*span, &context.GetSpan());
        EXPECT_EQ(context.GetCallAcceptTime(), state_->accept_time);
        EXPECT_EQ(context.GetStorageContext().Get(kCallData), state_->call_data.lock());
        ASSERT_FALSE(state_->auth_context.expired());
    }

    void OnCallFinish(ugrpc::server::MiddlewareCallContext& context, const std::optional<grpc::Status>& status)
        const override {
        const engine::TaskCancellationBlocker cancellation_blocker;
        state_->finish_status = status;
        state_->finish_hook_entered.Send();
        ASSERT_TRUE(state_->grpc_released.WaitForEventFor(utest::kMaxTestWaitTime));
        ASSERT_FALSE(state_->auth_context.expired()) << "ServerContext was destroyed before OnCallFinish completed";

        const auto& server_context = context.GetServerContext();
        EXPECT_EQ(utils::FindOptional(server_context.client_metadata(), kMetadataKey), kMetadataValue);
        if (!server_context.IsCancelled()) {
            EXPECT_FALSE(server_context.peer().empty());
        }
    }

    void PostCallFinish(ugrpc::server::MiddlewareCallContext& context, const std::optional<grpc::Status>& status)
        const override {
        EXPECT_FALSE(state_->post_call_finish_hook_called);
        state_->post_call_finish_hook_called = true;
        state_->post_call_finish_status = status;
        state_->post_call_finish_hook_entered.Send();
        const auto span = context.GetOptionalSpan();
        if (state_->start_hook_called) {
            ASSERT_TRUE(span);
            EXPECT_EQ(&*span, &tracing::Span::CurrentSpan());
        } else {
            EXPECT_FALSE(engine::current_task::IsTaskProcessorThread());
            EXPECT_FALSE(span);
        }
        EXPECT_EQ(context.GetCallAcceptTime(), state_->accept_time);

        ASSERT_FALSE(state_->auth_context.expired()) << "ServerContext was destroyed before PostCallFinish completed";
        const auto& server_context = context.GetServerContext();
        EXPECT_EQ(utils::FindOptional(server_context.client_metadata(), kMetadataKey), kMetadataValue);
        if (!server_context.IsCancelled()) {
            EXPECT_FALSE(server_context.peer().empty());
        }
        ASSERT_FALSE(state_->call_data.expired());
        EXPECT_EQ(context.GetStorageContext().Get(kCallData), state_->call_data.lock());
        EXPECT_EQ(*context.GetStorageContext().Get(kCallData), kCallDataValue);
    }

private:
    const std::shared_ptr<ContextLifetimeState> state_;
};

class ContextLifetimeService final : public sample::ugrpc::UnitTestServiceBase {
public:
    SayHelloResult SayHello(CallContext&, sample::ugrpc::GreetingRequest&& request) override {
        if (request.name() == kErrorRequest) {
            return grpc::Status{grpc::StatusCode::INVALID_ARGUMENT, kErrorRequest};
        }
        return sample::ugrpc::GreetingResponse{};
    }

    ReadManyResult ReadMany(CallContext&, sample::ugrpc::StreamGreetingRequest&&, ReadManyWriter& writer) override {
        writer.Write(sample::ugrpc::StreamGreetingResponse{});
        return grpc::Status::OK;
    }

    WriteManyResult WriteMany(CallContext&, WriteManyReader& reader) override {
        sample::ugrpc::StreamGreetingRequest request;
        EXPECT_TRUE(reader.Read(request));
        EXPECT_FALSE(reader.Read(request));
        return sample::ugrpc::StreamGreetingResponse{};
    }

    ChatResult Chat(CallContext&, ChatReaderWriter& stream) override {
        sample::ugrpc::StreamGreetingRequest request;
        EXPECT_TRUE(stream.Read(request));
        EXPECT_FALSE(stream.Read(request));
        stream.Write(sample::ugrpc::StreamGreetingResponse{});
        return grpc::Status::OK;
    }
};

class GenericContextLifetimeService final : public ugrpc::server::GenericServiceBase {
public:
    GenericResult Handle(GenericCallContext&, GenericReaderWriter& stream) override {
        grpc::ByteBuffer request;
        EXPECT_TRUE(stream.Read(request));
        return ugrpc::SerializeToByteBuffer(sample::ugrpc::GreetingResponse{});
    }
};

class CancellationMiddleware final : public ugrpc::server::MiddlewareBase {
public:
    void PreSendStatus(ugrpc::server::MiddlewareCallContext& context, grpc::Status&) const override {
        auto& server_context = context.GetServerContext();
        if (utils::FindOptional(server_context.client_metadata(), kCancelBeforeFinishMetadata)) {
            const engine::TaskCancellationBlocker cancellation_blocker;
            server_context.TryCancel();
            const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
            while (!server_context.IsCancelled() && !deadline.IsReached()) {
                engine::Yield();
            }
            ASSERT_TRUE(server_context.IsCancelled());
        }
    }
};

class RejectInPreCallStartMiddleware final : public ugrpc::server::MiddlewareBase {
public:
    void PreCallStart(ugrpc::server::MiddlewareCallContext& context) const override {
        context.SetError(grpc::Status{kAcceptanceErrorStatus});
    }

    void PostCallFinish(ugrpc::server::MiddlewareCallContext&, const std::optional<grpc::Status>&) const override {
        ADD_FAILURE() << "PostCallFinish must not run for the middleware that rejected the call in PreCallStart";
    }
};

template <typename Service>
class CallbackContextFixture : public ugrpc::tests::ServiceFixtureBase {
protected:
    explicit CallbackContextFixture(ugrpc::server::Middlewares extra_middlewares = {})
        : ServiceFixtureBase(ugrpc::server::ServerConfig{.use_callback_api = true})
    {
        GetServer().WithServerBuilder([this](grpc::ServerBuilder& builder) {
            builder.SetContextAllocator(std::make_unique<NotifyingContextAllocator>(state_));
        });
        ugrpc::server::Middlewares middlewares{
            std::make_shared<ContextLifetimeMiddleware>(state_),
            std::make_shared<CancellationMiddleware>()
        };
        for (auto& middleware : extra_middlewares) {
            middlewares.push_back(std::move(middleware));
        }
        SetServerMiddlewares(std::move(middlewares));
        RegisterService(service_);
        StartServer();
        client_.emplace(MakeClient<sample::ugrpc::UnitTestServiceClient>());
    }

    ~CallbackContextFixture() override {
        client_.reset();
        StopServer();
    }

    auto& Client() { return *client_; }

    static ugrpc::client::CallOptions MakeCallOptions() {
        ugrpc::client::CallOptions options;
        options.AddMetadata(kMetadataKey, kMetadataValue);
        return options;
    }

    void CheckContextReleased(
        std::optional<grpc::StatusCode> expected_status = grpc::StatusCode::OK,
        std::string_view expected_error_message = {}
    ) {
        ASSERT_TRUE(state_->finish_hook_entered.WaitForEventFor(utest::kMaxTestWaitTime));
        GetServer().StopServing();
        EXPECT_TRUE(state_->start_hook_called);
        EXPECT_TRUE(state_->auth_context.expired()) << "ServerContext leaked after the handler completed";
        const auto actual_status =
            state_->finish_status ? std::make_optional(state_->finish_status->error_code()) : std::nullopt;
        EXPECT_EQ(actual_status, expected_status);
        EXPECT_EQ(state_->finish_status ? state_->finish_status->error_message() : "", expected_error_message);
        EXPECT_TRUE(state_->post_call_finish_hook_called);
        const auto post_call_finish_status =
            state_->post_call_finish_status
                ? std::make_optional(state_->post_call_finish_status->error_code())
                : std::nullopt;
        EXPECT_EQ(post_call_finish_status, expected_status);
        EXPECT_EQ(
            state_->post_call_finish_status ? state_->post_call_finish_status->error_message() : "",
            expected_error_message
        );
        EXPECT_TRUE(state_->call_data.expired()) << "Call storage leaked after PostCallFinish";
    }

    void CheckContextReleasedBeforeStart() {
        ASSERT_TRUE(state_->post_call_finish_hook_entered.WaitForEventFor(utest::kMaxTestWaitTime));
        GetServer().StopServing();
        EXPECT_FALSE(state_->start_hook_called);
        EXPECT_FALSE(state_->finish_hook_entered.IsReady());
        EXPECT_TRUE(state_->post_call_finish_hook_called);
        ASSERT_TRUE(state_->post_call_finish_status.has_value());
        EXPECT_EQ(state_->post_call_finish_status->error_code(), kAcceptanceErrorStatus.error_code());
        EXPECT_EQ(state_->post_call_finish_status->error_message(), kAcceptanceErrorStatus.error_message());
        EXPECT_TRUE(state_->auth_context.expired()) << "ServerContext leaked after the call was rejected";
        EXPECT_TRUE(state_->call_data.expired()) << "Call storage leaked after PostCallFinish";
    }

private:
    const std::shared_ptr<ContextLifetimeState> state_{std::make_shared<ContextLifetimeState>()};
    Service service_;
    std::optional<sample::ugrpc::UnitTestServiceClient> client_;
};

using GrpcCallbackContextTest = CallbackContextFixture<ContextLifetimeService>;
using GrpcGenericCallbackContextTest = CallbackContextFixture<GenericContextLifetimeService>;

class GrpcCallbackRejectedContextTest : public CallbackContextFixture<ContextLifetimeService> {
protected:
    GrpcCallbackRejectedContextTest()
        : CallbackContextFixture({std::make_shared<RejectInPreCallStartMiddleware>()})
    {}
};

}  // namespace

UTEST_F(GrpcCallbackContextTest, Unary) {
    UEXPECT_NO_THROW(Client().SayHello({}, MakeCallOptions()));
    CheckContextReleased();
}

UTEST_F(GrpcCallbackContextTest, UnaryError) {
    sample::ugrpc::GreetingRequest request;
    request.set_name(kErrorRequest);
    UEXPECT_THROW(Client().SayHello(request, MakeCallOptions()), ugrpc::client::InvalidArgumentError);
    CheckContextReleased(grpc::StatusCode::INVALID_ARGUMENT, kErrorRequest);
}

UTEST_F(GrpcCallbackContextTest, ServerStreaming) {
    auto stream = Client().ReadMany({}, MakeCallOptions());
    sample::ugrpc::StreamGreetingResponse response;
    EXPECT_TRUE(stream.Read(response));
    EXPECT_FALSE(stream.Read(response));
    CheckContextReleased();
}

UTEST_F(GrpcCallbackContextTest, ClientStreaming) {
    auto stream = Client().WriteMany(MakeCallOptions());
    EXPECT_TRUE(stream.Write({}));
    UEXPECT_NO_THROW(stream.Finish());
    CheckContextReleased();
}

UTEST_F(GrpcCallbackContextTest, BidiStreaming) {
    auto stream = Client().Chat(MakeCallOptions());
    EXPECT_TRUE(stream.Write({}));
    EXPECT_TRUE(stream.WritesDone());
    sample::ugrpc::StreamGreetingResponse response;
    EXPECT_TRUE(stream.Read(response));
    EXPECT_FALSE(stream.Read(response));
    CheckContextReleased();
}

UTEST_F(GrpcGenericCallbackContextTest, Unary) {
    UEXPECT_NO_THROW(Client().SayHello({}, MakeCallOptions()));
    CheckContextReleased();
}

UTEST_F(GrpcCallbackContextTest, UnaryCancellationBeforeFinish) {
    auto options = MakeCallOptions();
    options.AddMetadata(kCancelBeforeFinishMetadata, kEnabledMetadataValue);
    UEXPECT_THROW(Client().SayHello({}, std::move(options)), ugrpc::client::CancelledError);
    CheckContextReleased(std::nullopt);
}

UTEST_F(GrpcCallbackContextTest, UnaryErrorCancellationBeforeFinish) {
    sample::ugrpc::GreetingRequest request;
    request.set_name(kErrorRequest);
    auto options = MakeCallOptions();
    options.AddMetadata(kCancelBeforeFinishMetadata, kEnabledMetadataValue);
    UEXPECT_THROW(Client().SayHello(request, std::move(options)), ugrpc::client::CancelledError);
    CheckContextReleased(std::nullopt);
}

UTEST_F(GrpcCallbackContextTest, ServerStreamingCancellationBeforeFinish) {
    auto options = MakeCallOptions();
    options.AddMetadata(kCancelBeforeFinishMetadata, kEnabledMetadataValue);
    auto stream = Client().ReadMany({}, std::move(options));
    sample::ugrpc::StreamGreetingResponse response;
    UEXPECT_THROW(while (stream.Read(response)){}, ugrpc::client::CancelledError);
    CheckContextReleased(std::nullopt);
}

UTEST_F(GrpcGenericCallbackContextTest, UnaryCancellationBeforeFinish) {
    auto options = MakeCallOptions();
    options.AddMetadata(kCancelBeforeFinishMetadata, kEnabledMetadataValue);
    UEXPECT_THROW(Client().SayHello({}, std::move(options)), ugrpc::client::CancelledError);
    CheckContextReleased(std::nullopt);
}

UTEST_F(GrpcCallbackRejectedContextTest, RejectedInPreCallStart) {
    UEXPECT_THROW_MSG(
        Client().SayHello({}, MakeCallOptions()),
        ugrpc::client::PermissionDeniedError,
        kAcceptanceErrorStatus.error_message()
    );
    CheckContextReleasedBeforeStart();
}

USERVER_NAMESPACE_END
