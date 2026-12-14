#include <userver/protobuf/impl/descriptor_collector.hpp>

#include <cstddef>
#include <vector>

#include <gmock/gmock.h>
#include <google/protobuf/stubs/common.h>
#include <gtest/gtest.h>

#include <userver/ugrpc/protobuf_visit.hpp>

USERVER_NAMESPACE_BEGIN

TEST(GetGeneratedMessages, Ok) {
    const ugrpc::DescriptorList generated_message = protobuf::impl::GetGeneratedMessages();

    // Generated RPCs may share request and response types.
#if GOOGLE_PROTOBUF_VERSION >= 4022000
    constexpr std::size_t kExpectedMessageCount = 11;
#else
    constexpr std::size_t kExpectedMessageCount = 9;
#endif

    EXPECT_EQ(generated_message.size(), kExpectedMessageCount);

    EXPECT_THAT(generated_message, testing::Contains(ugrpc::FindGeneratedMessage("Empty")));

    EXPECT_THAT(generated_message, testing::Contains(ugrpc::FindGeneratedMessage("sample.ugrpc.GreetingRequest")));
    EXPECT_THAT(generated_message, testing::Contains(ugrpc::FindGeneratedMessage("sample.ugrpc.GreetingResponse")));
    EXPECT_THAT(
        generated_message,
        testing::Contains(ugrpc::FindGeneratedMessage("sample.ugrpc.StreamGreetingRequest"))
    );
    EXPECT_THAT(
        generated_message,
        testing::Contains(ugrpc::FindGeneratedMessage("sample.ugrpc.StreamGreetingResponse"))
    );
    EXPECT_THAT(generated_message, testing::Contains(ugrpc::FindGeneratedMessage("google.protobuf.Empty")));
    EXPECT_THAT(
        generated_message,
        testing::Contains(ugrpc::FindGeneratedMessage("sample.ugrpc.MessageWithDifferentTypes"))
    );
    EXPECT_THAT(generated_message, testing::Contains(ugrpc::FindGeneratedMessage("sample.ugrpc.Proto2Request")));
    EXPECT_THAT(generated_message, testing::Contains(ugrpc::FindGeneratedMessage("sample.ugrpc.Proto2Response")));
}

USERVER_NAMESPACE_END
