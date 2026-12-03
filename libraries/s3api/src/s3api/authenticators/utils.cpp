#include <userver/s3api/authenticators/utils.hpp>

#include <algorithm>
#include <map>
#include <optional>
#include <sstream>
#include <string_view>

#include <userver/clients/http/request.hpp>
#include <userver/crypto/hash.hpp>
#include <userver/utils/datetime_light.hpp>
#include <userver/utils/text_light.hpp>
#include <userver/utils/trivial_map.hpp>

USERVER_NAMESPACE_BEGIN

namespace s3api::authenticators {

namespace {

constexpr utils::TrivialSet kSignedSubresources = [](auto selector) {
    return selector()
        .Case("acl")
        .Case("lifecycle")
        .Case("location")
        .Case("logging")
        .Case("notification")
        .Case("partNumber")
        .Case("policy")
        .Case("requestPayment")
        .Case("uploadId")
        .Case("uploads")
        .Case("versionId")
        .Case("versioning")
        .Case("versions")
        .Case("website");
};

std::string RemoveExcessiveSpaces(std::string value) {
    std::ranges::replace(value, '\n', ' ');
    const auto garbage = std::ranges::unique(value, [](char a, char b) { return a == ' ' && b == ' '; });
    value.erase(garbage.begin(), garbage.end());
    return value;
}

}  // namespace

std::string MakeHeaderDate() { return utils::datetime::UtcTimestring(utils::datetime::Now(), "%a, %d %b %Y %T %z"); }

std::string MakeHeaderContentMd5(const std::string& data) {
    return crypto::hash::weak::Md5(data, crypto::hash::OutputEncoding::kBase64);
}

std::string MakeStringToSign(
    const Request& request,
    const std::string& header_date,
    const std::optional<std::string>& header_content_md5
) {
    std::ostringstream signature;

    signature << ToStringView(request.method) << '\n';

    // md5
    {
        if (header_content_md5) {
            signature << *header_content_md5;
        }

        signature << '\n';
    }

    // content type
    {
        static const std::string kContentType{"Content-Type"};

        const auto it = request.headers.find(kContentType);

        if (it != request.headers.cend()) {
            signature << it->second;
        }

        signature << '\n';
    }

    // date
    signature << header_date << '\n';

    // CanonicalizedAmzHeaders
    {
        std::vector<std::pair<std::string, std::string>> canonical_headers;
        canonical_headers.reserve(request.headers.size());

        std::ranges::copy_if(request.headers, std::back_inserter(canonical_headers), [](const auto& header) {
            static constexpr std::string_view kAmzHeader = "x-amz-";
            return utils::text::ICaseStartsWith(header.first, kAmzHeader) && utils::text::IsAscii(header.first);
        });
        for (auto& header : canonical_headers) {
            utils::text::AsciiToLower(header.first);
        }
        std::ranges::sort(canonical_headers, [](const auto& header1, const auto& header2) {
            return header1.first < header2.first;
        });

        for (const auto& [header, value] : canonical_headers) {
            signature << header << ':' << RemoveExcessiveSpaces(value) << '\n';
        }
    }

    // CanonicalizedResource
    {
        // bucket
        if (!request.bucket.empty()) {
            signature << '/' + request.bucket;
        }

        // query
        {
            signature << '/' + request.req.substr(0, request.req.find('?'));
        }

        if (auto pos = request.req.find('?'); pos != std::string::npos) {
            const auto query = std::string_view{request.req}.substr(pos + 1);
            std::map<std::string_view, std::optional<std::string_view>> subresources;
            for (const auto subresource : utils::text::SplitIntoStringViewVector(query, "&")) {
                const auto eq_pos = subresource.find('=');
                const auto name = subresource.substr(0, eq_pos);

                if (kSignedSubresources.Contains(name)) {
                    std::optional<std::string_view> parameter_value;
                    if (eq_pos != std::string_view::npos) {
                        parameter_value = subresource.substr(eq_pos + 1);
                    }
                    subresources.emplace(name, parameter_value);
                }
            }

            bool is_first = true;
            for (auto& [subresource, value] : subresources) {
                signature << (is_first ? "?" : "&");
                is_first = false;
                if (value) {
                    signature << fmt::format("{}={}", subresource, *value);
                } else {
                    signature << subresource;
                }
            }
        }
    }

    return signature.str();
}

std::string MakeSignature(const std::string& string_to_sign, const Secret& secret_key) {
    return crypto::hash::HmacSha1(secret_key.GetUnderlying(), string_to_sign, crypto::hash::OutputEncoding::kBase64);
}

std::string MakeHeaderAuthorization(
    const std::string& string_to_sign,
    const std::string& access_key,
    const Secret& secret_key
) {
    return "AWS " + access_key + ":" + MakeSignature(string_to_sign, secret_key);
}

}  // namespace s3api::authenticators

USERVER_NAMESPACE_END
