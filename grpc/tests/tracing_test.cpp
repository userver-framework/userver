#include <userver/utest/utest.hpp>

#include <initializer_list>
#include <string_view>
#include <vector>

#include <gmock/gmock.h>

#include <userver/engine/task/current_task.hpp>
#include <userver/logging/log.hpp>
#include <userver/tracing/manager.hpp>
#include <userver/tracing/opentelemetry.hpp>
#include <userver/tracing/span.hpp>
#include <userver/tracing/tags.hpp>
#include <userver/tracing/tracer.hpp>
#include <userver/utest/log_capture_fixture.hpp>
#include <userver/utils/algo.hpp>
#include <userver/utils/async.hpp>

#include <ugrpc/impl/rpc_metadata.hpp>

#include <tests/unit_test_client.usrv.pb.hpp>
#include <tests/unit_test_service.usrv.pb.hpp>
#include <userver/ugrpc/impl/to_string.hpp>
#include <userver/ugrpc/tests/service.hpp>
#include <userver/ugrpc/tests/service_fixtures.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

template <typename MetadataMap>
grpc::string GetMetadataValue(const MetadataMap& metadata, const grpc::string& key) {
    return ugrpc::impl::ToGrpcString(utils::FindOrDefault(metadata, key));
}

const grpc::string kServerTraceId = "server-trace-id";
const grpc::string kServerSpanId = "server-span-id";
const grpc::string kServerLink = "server-link";
const grpc::string kServerParentSpanId = "server-parent-span-id";
const grpc::string kServerParentLink = "server-parent-link";
const grpc::string kServerSpanIdForChildLogs = "server-span-id-for-child-logs";
const grpc::string kClientTraceIdEcho = "client-trace-id-echo";
const grpc::string kClientSpanIdEcho = "client-span-id-echo";
const grpc::string kClientLinkEcho = "client-link-echo";
const grpc::string kClientTraceparentEcho = "client-traceparent-echo";
const grpc::string kClientTracestateEcho = "client-tracestate-echo";

class UnitTestServiceWithTracingChecks final : public sample::ugrpc::UnitTestServiceBase {
public:
    SayHelloResult SayHello(CallContext& context, sample::ugrpc::GreetingRequest&& /*request*/) override {
        SetMetadata(context.GetServerContext());
        return sample::ugrpc::GreetingResponse{};
    }

    ReadManyResult ReadMany(
        CallContext& context,
        sample::ugrpc::StreamGreetingRequest&& /*request*/,
        ReadManyWriter& /*writer*/
    ) override {
        SetMetadata(context.GetServerContext());
        return grpc::Status::OK;
    }

    WriteManyResult WriteMany(CallContext& context, WriteManyReader& /*reader*/) override {
        SetMetadata(context.GetServerContext());
        return sample::ugrpc::StreamGreetingResponse{};
    }

    ChatResult Chat(CallContext& context, ChatReaderWriter& /*stream*/) override {
        SetMetadata(context.GetServerContext());
        return grpc::Status::OK;
    }

private:
    static void SetMetadata(grpc::ServerContextBase& context) {
        const auto& span = tracing::Span::CurrentSpan();
        const auto& client_meta = context.client_metadata();

        context.AddInitialMetadata(kServerTraceId, ugrpc::impl::ToGrpcString(span.GetTraceId()));
        context.AddInitialMetadata(kServerSpanId, ugrpc::impl::ToGrpcString(span.GetSpanId()));
        context.AddInitialMetadata(kServerLink, ugrpc::impl::ToGrpcString(span.GetLink()));
        context.AddInitialMetadata(kServerParentSpanId, ugrpc::impl::ToGrpcString(span.GetParentId()));
        context.AddInitialMetadata(kServerParentLink, ugrpc::impl::ToGrpcString(span.GetParentLink()));
        context.AddInitialMetadata(
            kServerSpanIdForChildLogs,
            ugrpc::impl::ToGrpcString(span.GetSpanIdForChildLogs().value_or(std::string_view{}))
        );

        const auto echo_header = [&](const grpc::string& key, const grpc::string& echo_key) {
            if (const auto value = utils::FindOptionalRef(client_meta, key)) {
                context.AddInitialMetadata(echo_key, ugrpc::impl::ToGrpcString(*value));
            }
        };
        echo_header(ugrpc::impl::kXYaTraceId, kClientTraceIdEcho);
        echo_header(ugrpc::impl::kXYaSpanId, kClientSpanIdEcho);
        echo_header(ugrpc::impl::kXYaRequestId, kClientLinkEcho);
        echo_header(ugrpc::impl::kTraceParent, kClientTraceparentEcho);
        echo_header(ugrpc::impl::kTraceState, kClientTracestateEcho);
    }
};

class GrpcTracing
    : public ugrpc::tests::ServiceWithClientFixture<
          UnitTestServiceWithTracingChecks,
          sample::ugrpc::UnitTestServiceClient> {
    logging::DefaultLoggerLevelScope log_level_scope_{logging::Level::kInfo};
};

void CheckMetadata(const grpc::ClientContext& client_context) {
    const auto& metadata = client_context.GetServerInitialMetadata();
    const auto& span = tracing::Span::CurrentSpan();

    // - TraceId should propagate both to sub-spans within a single service,
    //   and from client to server
    // - Link should propagate within a single service, but not from client to
    //   server (a new link will be generated for the request processing task)
    // - SpanId should not propagate
    // - there are also ParentSpanId and ParentLink with obvious semantics
    // - client uses a detached sub-Span for the RPC

    // the checks below follow EXPECT_EQ(cause, effect) order
    EXPECT_EQ(span.GetTraceId(), GetMetadataValue(metadata, kClientTraceIdEcho));
    EXPECT_EQ(GetMetadataValue(metadata, kClientTraceIdEcho), GetMetadataValue(metadata, kServerTraceId));

    EXPECT_NE(span.GetSpanId(), GetMetadataValue(metadata, kClientSpanIdEcho));
    EXPECT_EQ(GetMetadataValue(metadata, kClientSpanIdEcho), GetMetadataValue(metadata, kServerParentSpanId));
    EXPECT_NE(GetMetadataValue(metadata, kServerParentSpanId), GetMetadataValue(metadata, kServerSpanId));

    EXPECT_EQ(span.GetLink(), GetMetadataValue(metadata, kClientLinkEcho));
    EXPECT_EQ(GetMetadataValue(metadata, kClientLinkEcho), GetMetadataValue(metadata, kServerParentLink));
    EXPECT_NE(GetMetadataValue(metadata, kServerParentLink), GetMetadataValue(metadata, kServerLink));
}

}  // namespace

UTEST_F(GrpcTracing, UnaryRPC) {
    sample::ugrpc::GreetingRequest out;
    out.set_name("userver");
    auto future = GetClient().AsyncSayHello(out);
    UEXPECT_NO_THROW(future.Get());
    CheckMetadata(future.GetContext().GetClientContext());
}

UTEST_F(GrpcTracing, InputStream) {
    sample::ugrpc::StreamGreetingRequest out;
    out.set_name("userver");
    out.set_number(42);
    sample::ugrpc::StreamGreetingResponse in;
    auto call = GetClient().ReadMany(out);
    EXPECT_FALSE(call.Read(in));
    CheckMetadata(call.GetContext().GetClientContext());
}

UTEST_F(GrpcTracing, OutputStream) {
    auto call = GetClient().WriteMany();
    UEXPECT_NO_THROW(call.Finish());
    CheckMetadata(call.GetContext().GetClientContext());
}

UTEST_F(GrpcTracing, BidirectionalStream) {
    sample::ugrpc::StreamGreetingResponse in;
    auto call = GetClient().Chat();
    EXPECT_FALSE(call.Read(in));
    CheckMetadata(call.GetContext().GetClientContext());
}

UTEST_F(GrpcTracing, SpansInDifferentRPCs) {
    sample::ugrpc::GreetingRequest out;
    out.set_name("userver");

    auto future1 = GetClient().AsyncSayHello(out);
    future1.Get();
    const auto& metadata1 = future1.GetContext().GetClientContext().GetServerInitialMetadata();

    auto future2 = GetClient().AsyncSayHello(out);
    future2.Get();
    const auto& metadata2 = future2.GetContext().GetClientContext().GetServerInitialMetadata();

    EXPECT_EQ(GetMetadataValue(metadata1, kServerTraceId), GetMetadataValue(metadata2, kServerTraceId));
    EXPECT_NE(GetMetadataValue(metadata1, kServerSpanId), GetMetadataValue(metadata2, kServerSpanId));
    EXPECT_NE(GetMetadataValue(metadata1, kServerParentSpanId), GetMetadataValue(metadata2, kServerParentSpanId));
    EXPECT_NE(GetMetadataValue(metadata1, kServerLink), GetMetadataValue(metadata2, kServerLink));
    EXPECT_EQ(GetMetadataValue(metadata1, kServerParentLink), GetMetadataValue(metadata2, kServerParentLink));
}

UTEST_F(GrpcTracing, BackgroundTaskPreservesOtelContext) {
    for (const auto flags : {"00", "02", "01", "03"}) {
        for (const bool sampled : {false, true}) {
            SCOPED_TRACE(flags);
            SCOPED_TRACE(sampled);
            tracing::Span span("parent");
            span.SetSampled(sampled);
            tracing::SetInheritedOtelTracingData("vendor=abc,foo=bar", flags);

            utils::AsyncBackground("background-rpc", engine::current_task::GetTaskProcessor(), [this, flags, sampled] {
                EXPECT_EQ(tracing::Span::CurrentSpan().IsSampled(), sampled);
                auto future = GetClient().AsyncSayHello(sample::ugrpc::GreetingRequest{});
                future.Get();
                const auto& metadata = future.GetContext().GetClientContext().GetServerInitialMetadata();
                const auto traceparent = GetMetadataValue(metadata, kClientTraceparentEcho);
                const auto parsed = tracing::opentelemetry::ExtractTraceParentDataView(traceparent);
                ASSERT_TRUE(parsed.has_value()) << parsed.error();
                EXPECT_EQ(parsed->trace_id, tracing::Span::CurrentSpan().GetTraceId());
                EXPECT_EQ(parsed->trace_flags, flags);
                EXPECT_EQ(GetMetadataValue(metadata, kClientTracestateEcho), "vendor=abc,foo=bar");
            }).Get();
        }
    }
}

using GrpcTracingMetadata = utest::LogCaptureFixture<GrpcTracing>;

UTEST_F(GrpcTracingMetadata, ReportsSkippedHeadersInOneWarning) {
    const auto span = tracing::Span::MakeSpan("parent", "invalid\ttrace", "", "invalid\tlink");
    tracing::SetInheritedOtelTracingData("vendor=ok", "01");
    GetLogCapture().Clear();

    auto future = GetClient().AsyncSayHello(sample::ugrpc::GreetingRequest{});
    UEXPECT_NO_THROW(future.Get());

    const auto& metadata = future.GetContext().GetClientContext().GetServerInitialMetadata();
    EXPECT_FALSE(metadata.contains(kClientTraceIdEcho));
    EXPECT_TRUE(metadata.contains(kClientSpanIdEcho));
    EXPECT_FALSE(metadata.contains(kClientLinkEcho));
    EXPECT_FALSE(metadata.contains(kClientTraceparentEcho));
    EXPECT_FALSE(metadata.contains(kClientTracestateEcho));

    const auto warning = utest::GetSingleLog(GetLogCapture().Filter([](const utest::LogRecord& log) {
        return log.GetLevel() == logging::Level::kWarning;
    }));
    EXPECT_THAT(warning.GetText(), testing::HasSubstr("x-yatraceid"));
    EXPECT_THAT(warning.GetText(), testing::HasSubstr("x-yarequestid"));
    EXPECT_THAT(warning.GetText(), testing::HasSubstr("traceparent"));
    EXPECT_THAT(warning.GetText(), testing::HasSubstr("tracestate"));
    EXPECT_THAT(warning.GetText(), testing::Not(testing::HasSubstr("x-yaspanid")));
}

UTEST_F(GrpcTracing, SkipsInvalidTracestate) {
    const tracing::Span span("parent");
    tracing::SetInheritedOtelTracingData("vendor=non-printable\t", "01");

    auto future = GetClient().AsyncSayHello(sample::ugrpc::GreetingRequest{});
    UEXPECT_NO_THROW(future.Get());

    const auto& metadata = future.GetContext().GetClientContext().GetServerInitialMetadata();
    EXPECT_FALSE(metadata.contains(kClientTracestateEcho));
    EXPECT_TRUE(metadata.contains(kClientTraceIdEcho));
    EXPECT_TRUE(metadata.contains(kClientTraceparentEcho));
}

UTEST_F(GrpcTracingMetadata, ValidHeadersDoNotWarn) {
    const tracing::Span span("parent");
    SetDefaultLoggerLevel(logging::Level::kWarning);
    GetLogCapture().Clear();

    UEXPECT_NO_THROW(GetClient().SayHello(sample::ugrpc::GreetingRequest{}));

    EXPECT_TRUE(GetLogCapture().GetAll().empty());
}

UTEST_F(GrpcTracing, OmitsInvalidTracingMetadata) {
    auto parent = tracing::Span::MakeSpan("parent", "invalid\ttrace", "invalid\tspan", "invalid\tlink");
    // Make the RPC span propagate the supplied parent span ID.
    parent.SetLocalLogLevel(logging::Level::kWarning);
    ASSERT_EQ(parent.GetSpanIdForPropagation(), "invalid\tspan");
    tracing::SetInheritedOtelTracingData("vendor=invalid\tstate", "01");

    auto future = GetClient().AsyncSayHello(sample::ugrpc::GreetingRequest{});
    UEXPECT_NO_THROW(future.Get());

    const auto& metadata = future.GetContext().GetClientContext().GetServerInitialMetadata();
    for (const auto& key :
         {kClientTraceIdEcho, kClientSpanIdEcho, kClientLinkEcho, kClientTraceparentEcho, kClientTracestateEcho})
    {
        EXPECT_FALSE(metadata.contains(key)) << key;
    }
}

UTEST_F(GrpcTracing, NotLoggableSpansPropagateTraceId) {
    const tracing::TracingStateGuard tracing_state_guard;
    tracing::SetSpanLogLevel(logging::Level::kWarning);
    const auto root_span = tracing::Span::MakeRootSpan("not-loggable-root");
    ASSERT_FALSE(root_span.GetSpanIdForChildLogs().has_value());

    auto future = GetClient().AsyncSayHello(sample::ugrpc::GreetingRequest{});
    UEXPECT_NO_THROW(future.Get());
    const auto& metadata = future.GetContext().GetClientContext().GetServerInitialMetadata();

    EXPECT_EQ(GetMetadataValue(metadata, kClientTraceIdEcho), root_span.GetTraceId());
    EXPECT_EQ(GetMetadataValue(metadata, kServerTraceId), root_span.GetTraceId());
    EXPECT_FALSE(GetMetadataValue(metadata, kClientSpanIdEcho).empty());
    EXPECT_EQ(GetMetadataValue(metadata, kClientSpanIdEcho), GetMetadataValue(metadata, kServerParentSpanId));

    const auto traceparent = GetMetadataValue(metadata, kClientTraceparentEcho);
    const auto parsed = tracing::opentelemetry::ExtractTraceParentDataView(traceparent);
    ASSERT_TRUE(parsed.has_value()) << parsed.error();
    EXPECT_EQ(parsed->trace_id, root_span.GetTraceId());
    EXPECT_EQ(parsed->span_id, GetMetadataValue(metadata, kClientSpanIdEcho));
}

UTEST_F(GrpcTracing, BackgroundTaskWithoutOtelContextDefaultsToSampled) {
    utils::AsyncBackground("background-rpc", engine::current_task::GetTaskProcessor(), [this] {
        auto future = GetClient().AsyncSayHello(sample::ugrpc::GreetingRequest{});
        future.Get();
        const auto& metadata = future.GetContext().GetClientContext().GetServerInitialMetadata();
        const auto traceparent = GetMetadataValue(metadata, kClientTraceparentEcho);
        const auto parsed = tracing::opentelemetry::ExtractTraceParentDataView(traceparent);
        ASSERT_TRUE(parsed.has_value()) << parsed.error();
        EXPECT_EQ(parsed->trace_flags, "01");
        EXPECT_TRUE(GetMetadataValue(metadata, kClientTracestateEcho).empty());
    }).Get();
}

namespace {

constexpr std::string_view kSayHelloCallName = "sample.ugrpc.UnitTestService/SayHello";

class GrpcTracingCallSpanLogging : public utest::LogCaptureFixture<> {
protected:
    struct CallResult {
        grpc::string server_span_id;
        grpc::string server_span_id_for_child_logs;
        std::vector<utest::LogRecord> call_span_logs;
    };

    CallResult MakeCall(bool always_log_call_spans) {
        const tracing::TracingStateGuard tracing_state_guard;
        tracing::SetSpanLogLevel(logging::Level::kWarning);

        UnitTestServiceWithTracingChecks service_impl;
        ugrpc::tests::ServiceBase service;
        service.GetServer().AddService(
            service_impl,
            {
                .task_processor = engine::current_task::GetTaskProcessor(),
                .middlewares = {},
                .status_codes_log_level = {},
                .config_source = service.GetConfigSource(),
                .always_log_call_spans = always_log_call_spans,
            }
        );
        service.StartServer();
        auto client = service.MakeClient<sample::ugrpc::UnitTestServiceClient>();
        GetLogCapture().Clear();

        auto future = client.AsyncSayHello(sample::ugrpc::GreetingRequest{});
        future.Get();
        const auto& metadata = future.GetContext().GetClientContext().GetServerInitialMetadata();
        CallResult result{
            GetMetadataValue(metadata, kServerSpanId),
            GetMetadataValue(metadata, kServerSpanIdForChildLogs),
            {},
        };

        // The server writes the call span after Finish, possibly after the client has returned.
        service.GetServer().StopServing();
        result.call_span_logs = GetLogCapture().Filter(
            "",
            {{
                {std::string_view("span_kind"), std::string_view("server")},
                {std::string_view("stopwatch_name"), kSayHelloCallName},
            }}
        );
        return result;
    }
};

}  // namespace

UTEST_F(GrpcTracingCallSpanLogging, AlwaysLogCallSpans) {
    const auto result = MakeCall(true);

    EXPECT_EQ(result.server_span_id_for_child_logs, result.server_span_id);
    const auto span_log = utest::GetSingleLog(result.call_span_logs);
    EXPECT_EQ(span_log.GetTag("span_id"), result.server_span_id) << span_log;
    EXPECT_EQ(span_log.GetTagOptional(tracing::kGrpcCode), "OK") << span_log;
    EXPECT_EQ(span_log.GetTagOptional("grpc_component"), "server") << span_log;
    EXPECT_EQ(span_log.GetTagOptional("meta_type"), kSayHelloCallName) << span_log;
}

UTEST_F(GrpcTracingCallSpanLogging, CallSpanFollowsSpanLogLevelByDefault) {
    const auto result = MakeCall(false);

    EXPECT_NE(result.server_span_id_for_child_logs, result.server_span_id);
    EXPECT_TRUE(result.call_span_logs.empty());
}

USERVER_NAMESPACE_END
