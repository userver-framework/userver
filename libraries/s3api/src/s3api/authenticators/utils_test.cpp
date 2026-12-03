#include <userver/s3api/authenticators/utils.hpp>

#include <optional>
#include <string_view>

#include <userver/utils/mock_now.hpp>

#include <userver/utest/utest.hpp>

USERVER_NAMESPACE_BEGIN

namespace s3api::authenticators {

TEST(S3ApiUtils, MakeHeaderDate) {
    const auto mock_time = std::chrono::system_clock::from_time_t(1567534400);
    utils::datetime::MockNowSet(mock_time);
    EXPECT_EQ("Tue, 03 Sep 2019 18:13:20 +0000", s3api::authenticators::MakeHeaderDate());
}

TEST(S3ApiUtils, CanonicalizesV2RequestOutsideTaskProcessor) {
    Request request;
    request.method = clients::http::HttpMethod::kGet;
    request.bucket = "bucket";
    request.req = "object?uploads&ignored=value&partNumber=2&acl=";
    request.headers[std::string_view{"X-Amz-Meta-Example"}] = "one  two";

    EXPECT_EQ(
        MakeStringToSign(request, "date", std::nullopt),
        "GET\n\n\ndate\nx-amz-meta-example:one two\n/bucket/object?acl=&partNumber=2&uploads"
    );
}

TEST(S3ApiUtils, V2SignatureSkipsNonAsciiHeaderNames) {
    Request request;
    request.method = clients::http::HttpMethod::kGet;
    request.bucket = "bucket";
    request.req = "object";
    request.headers[std::string_view{"x-amz-meta-\xc3\xa9"}] = "ignored";
    request.headers[std::string_view{"X-Amz-Meta-Example"}] = "included";

    EXPECT_EQ(
        MakeStringToSign(request, "date", std::nullopt),
        "GET\n\n\ndate\nx-amz-meta-example:included\n/bucket/object"
    );
}

}  // namespace s3api::authenticators

USERVER_NAMESPACE_END
