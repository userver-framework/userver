#include <string_view>

#include <fmt/format.h>
#include <gmock/gmock.h>

#include <userver/utest/utest.hpp>

#include <sys/param.h>

#include <userver/server/http/http_response_cookie.hpp>
#include <userver/utils/small_string.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

#if defined(BSD) && !defined(__APPLE__)
constexpr std::string_view kHttpCookieTimezone = "UTC";
#else
constexpr std::string_view kHttpCookieTimezone = "GMT";
#endif

}  // namespace

TEST(HttpCookie, Simple) {
    server::http::Cookie cookie{"name1", "value1"};
    EXPECT_EQ(cookie.ToString(), "name1=value1");

    EXPECT_FALSE(cookie.IsPartitioned());
    cookie.SetPartitioned();
    EXPECT_TRUE(cookie.IsPartitioned());
    EXPECT_FALSE(cookie.IsSecure());
    EXPECT_TRUE(cookie.SameSite().empty());
    EXPECT_TRUE(cookie.Domain().empty());
    EXPECT_EQ(cookie.ToString(), "name1=value1; Partitioned");

    cookie.SetPartitioned();
    EXPECT_EQ(cookie.ToString(), "name1=value1; Partitioned");

    cookie.SetSecure().SetHttpOnly();
    EXPECT_EQ(cookie.ToString(), "name1=value1; Secure; HttpOnly; Partitioned");
    cookie.SetMaxAge(std::chrono::seconds{3600});
    EXPECT_EQ(cookie.ToString(), "name1=value1; Max-Age=3600; Secure; HttpOnly; Partitioned");
    cookie.SetPath("/");
    EXPECT_EQ(cookie.ToString(), "name1=value1; Path=/; Max-Age=3600; Secure; HttpOnly; Partitioned");
    cookie.SetDomain("domain.com");
    EXPECT_EQ(
        cookie.ToString(),
        "name1=value1; Domain=domain.com; Path=/; Max-Age=3600; Secure; "
        "HttpOnly; Partitioned"
    );
    cookie.SetExpires(std::chrono::system_clock::time_point{std::chrono::seconds{1560358305}});

    const auto expected = fmt::format(
        "name1=value1; Domain=domain.com; Path=/; Expires=Wed, 12 Jun 2019 "
        "16:51:45 {}; Max-Age=3600; Secure; HttpOnly; Partitioned",
        kHttpCookieTimezone
    );
    EXPECT_EQ(cookie.ToString(), expected);

    cookie.SetSameSite("None");
    const auto expected2 = fmt::format(
        "name1=value1; Domain=domain.com; Path=/; Expires=Wed, 12 Jun 2019 "
        "16:51:45 {}; Max-Age=3600; Secure; SameSite=None; HttpOnly; Partitioned",
        kHttpCookieTimezone
    );
    EXPECT_EQ(cookie.ToString(), expected2);

    EXPECT_EQ(cookie.Name(), "name1");
    EXPECT_EQ(cookie.Value(), "value1");
    EXPECT_TRUE(cookie.IsSecure());
    EXPECT_TRUE(cookie.IsHttpOnly());
    EXPECT_FALSE(cookie.IsPermanent());
    EXPECT_EQ(cookie.Path(), "/");
    EXPECT_EQ(cookie.Domain(), "domain.com");
    EXPECT_EQ(cookie.MaxAge().count(), 3600);
    EXPECT_EQ(cookie.SameSite(), "None");
    EXPECT_EQ(
        cookie.Expires().time_since_epoch().count() * std::chrono::system_clock::period::num /
            std::chrono::system_clock::period::den,
        1560358305L
    );
    cookie.SetPermanent();
    EXPECT_TRUE(cookie.IsPermanent());
    EXPECT_GT(
        cookie.Expires().time_since_epoch().count() * std::chrono::system_clock::period::num /
            std::chrono::system_clock::period::den,
        1560358305L
    );
}

TEST(HttpCookie, Validation) {
    const std::vector<std::pair<std::string, std::string>> goods = {
        {"name", "value"},                               //
        {"a+b", "value"},                                //
        {"name", ""},                                    //
        {"name", "\"\""},                                //
        {"name", "\"value\""},                           //
        {"name", "!#$%&'()*+-./09:<=>?@AZ[]^_`az{|}~"},  //
        {"na%20%me%", "%20%"},                           //
    };

    const std::vector<std::pair<std::string, std::string>> bads = {
        {"", "value"},      //
        {"a=b", "value"},   //
        {"a b", "value"},   //
        {"a\tb", "value"},  //
        {"a/b", "value"},   //
        {"a;b", "value"},   //
        {"a@b", "value"},   //

        {"name", "\""},           //
        {"name", "a\"b"},         //
        {"name", "\"a"},          //
        {"name", "a\""},          //
        {"name", " "},            //
        {"name", R"(" ")"},       //
        {"name", R"("val ue")"},  //
        {"name", R"("val"ue")"},  //
        {"name", ","},            //
        {"name", ";"},            //
        {"name", "\\"},           //

        {"name", "\x80"},       //
        {"na\x80me", "value"},  //
        {"name", "val\xFFue"},  //
        {"na\xFFme", "value"},  //
        {"name", "val\xABue"},  //
        {"na\xABme", "value"},  //
        {"name", "валуе"},      //
        {"наме", "value"},      //
    };

    auto create_cookie = [](const std::pair<std::string, std::string>& kv) {
        return server::http::Cookie{kv.first, kv.second};
    };

    for (const auto& good : goods) {
        UEXPECT_NO_THROW(create_cookie(good));
    }

    for (const auto& bad : bads) {
        UEXPECT_THROW(create_cookie(bad), std::runtime_error);
    }
}

TEST(HttpCookie, AttributeValidation) {
    // Path, Domain and SameSite are serialized verbatim into the Set-Cookie
    // header, so a control character (most importantly CR/LF) or ';' must be
    // rejected just like in the name and value, otherwise it injects into the
    // response.
    const std::vector<std::string> bad_attributes = {
        "/\r\nSet-Cookie: injected=1",  //
        "do\rmain",                     //
        "pa\nth",                       //
        "a\tb",                         //
        std::string("a\0b", 3),         //
        "value\x7f",                    //
        "/path; Domain=evil.test",      //
    };
    for (const auto& bad : bad_attributes) {
        server::http::Cookie cookie{"name", "value"};
        UEXPECT_THROW(cookie.SetPath(bad), std::runtime_error);
        UEXPECT_THROW(cookie.SetDomain(bad), std::runtime_error);
        UEXPECT_THROW(cookie.SetSameSite(bad), std::runtime_error);
    }

    server::http::Cookie cookie{"name", "value"};
    UEXPECT_NO_THROW(cookie.SetPath("/some/path"));
    UEXPECT_NO_THROW(cookie.SetDomain("sub.domain.test"));
    UEXPECT_NO_THROW(cookie.SetSameSite("None"));
    EXPECT_THAT(cookie.ToString(), testing::Not(testing::HasSubstr("\r\n")));
}

TEST(HttpCookie, FromString) {
    const std::vector<std::string> good_cookies_as_str = {
        // NOLINTNEXTLINE(bugprone-suspicious-missing-comma)
        "name1=value1; Domain=domain.com; Path=/; Expires=Wed, 12 Jun 2019 "
        "16:51:45 GMT; Max-Age=3600; Secure; SameSite=None; HttpOnly",
        "name1=value1; Domain=domain.com; Path=/; Expires=Wed, 12 Jun 2019 "
        "16:51:45 GMT; Max-Age=0; Secure; SameSite=None; HttpOnly",
        "name1=value1; Domain=domain.com; Path=/my_beautiful_path; "
        "Expires=Thu, 01 Jan 1970 00:00:00 GMT; Max-Age=1800; Secure; "
        "SameSite=None; HttpOnly",
        "name1=; Domain=domain.com; Path=/my_beautiful_path; "
        "Expires=Thu, 01 Jan 1970 00:00:00 GMT; Max-Age=1800; Secure; "
        "SameSite=None; HttpOnly",
        "name=",
        "-|0|||-=",
        "name=value; Partitioned",
        "name=value; Path=/; Max-Age=3600; Secure; SameSite=None; HttpOnly; Partitioned",
        "name=value; Domain=domain.com; Path=/; Expires=Wed, 12 Jun 2019 "
        "16:51:45 GMT; Max-Age=3600; Secure; SameSite=None; HttpOnly; Partitioned",
        "name=; Path=/; Expires=Thu, 01 Jan 1970 00:00:00 GMT; Max-Age=0; "
        "Secure; SameSite=None; HttpOnly; Partitioned",
    };
    for (const auto& cookie_as_str : good_cookies_as_str) {
        SCOPED_TRACE(cookie_as_str);
        auto cookie = server::http::Cookie::FromString(cookie_as_str);
        ASSERT_TRUE(cookie.has_value());
        EXPECT_EQ(cookie.value().ToString(), cookie_as_str);
    }

    const std::string obsolete_time_format_cookie_as_str =
        "name1=value1; Domain=domain.com; Path=/; Expires=Wed, 12-Jun-2019 "
        "16:51:45 GMT; Max-Age=3600; Secure; SameSite=None; HttpOnly";
    const std::string expected =
        "name1=value1; Domain=domain.com; Path=/; Expires=Wed, 12 Jun 2019 "
        "16:51:45 GMT; Max-Age=3600; Secure; SameSite=None; HttpOnly";
    EXPECT_EQ(server::http::Cookie::FromString(obsolete_time_format_cookie_as_str).value().ToString(), expected);

    const utils::StrIcaseEqual equal;
    const std::vector<std::string> cookies_as_str_icase = {
        "name1=value1; Domain=domain.com; Path=/; Expires=Wed, 12 Jun 2019 "
        "16:51:45 GMT; Max-Age=3600; Secure; SameSite=None; HttpOnly",
        "name1=value1; Domain=domain.com; Path=/; Expires=Wed, 12 Jun 2019 "
        "16:51:45 GMT; Max-Age=0; secure; SameSItE=None; HttpOnly",
        "name1=value1; Domain=domain.com; path=/my_beautiful_path; "
        "expires=Thu, 01 Jan 1970 00:00:00 GMT; mAx-Age=1800; Secure; "
        "SameSite=None; httponly",
        "name1=; domain=domain.com; path=/my_beautiful_path; "
        "expires=Thu, 01 Jan 1970 00:00:00 GMT; max-age=1800; secure; "
        "samesite=None; httponly",
    };
    for (const auto& cookie_as_str : cookies_as_str_icase) {
        auto cookie = server::http::Cookie::FromString(cookie_as_str);
        EXPECT_TRUE(equal(cookie.value().ToString(), cookie_as_str));
    }

    const std::vector<std::string> partitioned_cookies_as_str = {
        "name=value; partitioned; Secure",
        "name=value; Secure; PaRtItIoNeD",
        "name=value; Partitioned; Secure; partitioned",
    };
    for (const auto& cookie_as_str : partitioned_cookies_as_str) {
        SCOPED_TRACE(cookie_as_str);
        const auto cookie = server::http::Cookie::FromString(cookie_as_str);
        ASSERT_TRUE(cookie.has_value());
        EXPECT_TRUE(cookie->IsPartitioned());
        EXPECT_EQ(cookie->ToString(), "name=value; Secure; Partitioned");
    }

    const std::vector<std::string> bad_cookies_as_str = {
        // NOLINTNEXTLINE(bugprone-suspicious-missing-comma)
        "name1=value1; Domain=domain.com; Path=; Expires=Wed, 12 Jun 2019 "
        "16:51:45 GMT; Max-Age=0; Secure; SameSite=None; HttpOnly",
        "name1=value1; Domain=domain.com; Path=; Expires=Wed, 12_Jun_2019 "
        "16:51:45 GMT; Max-Age=0; Secure; SameSite=None; HttpOnly",
        "name1=value1; Domain=domain.com; Path=/my_beautiful_path; "
        "Expires=Thu, 01 Jan 1969 00:00:00 GMT; Max-Age=1800; Secure; "
        "SameSite=None; HttpOnly",
        "name1=; Domain; Path=/my_beautiful_path; "
        "Expires=Thu, 01 Jan 1970 00:00:00 GMT; Max-Age=1800; Secure; "
        "SameSite=None; HttpOnly",
        "name1=; Domain=domain.com; Path=/my_beautiful_path; ",
        "name;Path=/",
        "name; Path=/",
        " -|0|||-=",
        "name",
        "name=;",
        "name=1;Domain=;",
        "name=;Domain=;",
        "name=1;Domain=",
        "name=1; Domain="
        "name=;Domain=domain.com",
    };
    for (const auto& cookie_as_str : bad_cookies_as_str) {
        auto cookie = server::http::Cookie::FromString(cookie_as_str);
        EXPECT_FALSE(equal(cookie.value().ToString(), cookie_as_str));
    }
}

TEST(HttpCookie, AppendToString) {
    auto cookie = server::http::Cookie::FromString(
        "name1=value1; Domain=domain.com; Path=/; Expires=Wed, 12 Jun 2019 "
        "16:51:45 GMT; Max-Age=3600; Secure; SameSite=None; HttpOnly"
    );
    utils::SmallString<http::headers::kTypicalHeadersSize> str{"*Previous string content *"};
    cookie->AppendToString(str);
    EXPECT_EQ(
        str,
        "*Previous string content *name1=value1; Domain=domain.com; "
        "Path=/; Expires=Wed, 12 Jun 2019 "
        "16:51:45 GMT; Max-Age=3600; Secure; SameSite=None; HttpOnly"
    );
    str.clear();
    cookie->AppendToString(str);
    EXPECT_EQ(
        str,
        "name1=value1; Domain=domain.com; Path=/; Expires=Wed, 12 Jun 2019 "
        "16:51:45 GMT; Max-Age=3600; Secure; SameSite=None; HttpOnly"
    );
    str.clear();
    const std::string large_name(2048, 'a');
    const auto large_cookie_as_str = fmt::format(
        "name1={}; Domain=domain.com; Path=/; Expires=Wed, 12 Jun 2019 "
        "16:51:45 GMT; Max-Age=3600; Secure; SameSite=None; HttpOnly",
        large_name
    );
    cookie = server::http::Cookie::FromString(large_cookie_as_str);
    ASSERT_TRUE(cookie.has_value());
    cookie->AppendToString(str);
    EXPECT_EQ(str, large_cookie_as_str);

    const auto partitioned_cookie_as_str =
        fmt::format("name={}; Path=/; Secure; SameSite=None; HttpOnly; Partitioned", large_name);
    cookie = server::http::Cookie::FromString(partitioned_cookie_as_str);
    ASSERT_TRUE(cookie.has_value());

    utils::SmallString<http::headers::kTypicalHeadersSize> partitioned_str{"previous content: "};
    cookie->AppendToString(partitioned_str);
    EXPECT_EQ(partitioned_str, fmt::format("previous content: {}", partitioned_cookie_as_str));

    partitioned_str.clear();
    cookie->AppendToString(partitioned_str);
    EXPECT_EQ(partitioned_str, partitioned_cookie_as_str);
}

USERVER_NAMESPACE_END
