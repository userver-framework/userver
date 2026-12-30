#include <curl-ev/easy.hpp>

#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>

#include <curl-ev/native.hpp>
#include <curl-ev/string_list.hpp>
#include <curl-ev/wrappers.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

std::vector<std::string> ToVector(const curl::string_list& list) {
    std::vector<std::string> result;
    for (const auto* elem = list.native_handle(); elem; elem = elem->next) {
        result.emplace_back(elem->data);
    }
    return result;
}

// An easy without a multi is enough for the options that do not perform requests.
curl::easy MakeUnboundEasy() {
    curl::impl::CurlGlobal::Init();
    return curl::easy{curl::native::curl_easy_init(), nullptr};
}

}  // namespace

TEST(CurlEasy, AddResolveReplacesAddressOfKnownHostPort) {
    auto easy_handle = MakeUnboundEasy();
    const auto resolves = std::make_shared<curl::string_list>();
    easy_handle.set_resolves(resolves);

    easy_handle.add_resolve("example.com", "80", "1.2.3.4");
    easy_handle.add_resolve("example.com", "80", "5.6.7.8");

    const std::vector<std::string> expected{"example.com:80:5.6.7.8"};
    EXPECT_EQ(ToVector(*resolves), expected);
}

TEST(CurlEasy, AddResolveKeepsEntryShorterThanNewHostPort) {
    auto easy_handle = MakeUnboundEasy();
    const auto resolves = std::make_shared<curl::string_list>();
    easy_handle.set_resolves(resolves);

    easy_handle.add_resolve("a.com", "80", "1.2.3.4");
    easy_handle.add_resolve("verylonghostname.example.com", "80", "5.6.7.8");

    const std::vector<std::string> expected{"a.com:80:1.2.3.4", "verylonghostname.example.com:80:5.6.7.8"};
    EXPECT_EQ(ToVector(*resolves), expected);
}

USERVER_NAMESPACE_END
