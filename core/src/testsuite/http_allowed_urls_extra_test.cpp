#include <userver/testsuite/http_allowed_urls_extra.hpp>

#include <userver/utest/utest.hpp>

USERVER_NAMESPACE_BEGIN

UTEST(HttpAllowedUrlsExtra, SnapshotSurvivesUpdates) {
    testsuite::HttpAllowedUrlsExtra urls;
    EXPECT_TRUE(urls.GetAllowedUrlsExtra().empty());

    urls.SetAllowedUrlsExtra({"http://first/", "http://second/"});
    const auto snapshot = urls.GetAllowedUrlsExtra();
    urls.SetAllowedUrlsExtra({"http://third/"});
    EXPECT_EQ(snapshot, (std::vector<std::string>{"http://first/", "http://second/"}));
    EXPECT_EQ(urls.GetAllowedUrlsExtra(), std::vector<std::string>{"http://third/"});

    urls.SetAllowedUrlsExtra({});
    EXPECT_TRUE(urls.GetAllowedUrlsExtra().empty());
}

USERVER_NAMESPACE_END
