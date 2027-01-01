#include <string_view>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <userver/server/handlers/auth/digest/directives.hpp>
#include <userver/server/handlers/auth/digest/directives_parser.hpp>
#include <userver/server/handlers/auth/digest/exception.hpp>

USERVER_NAMESPACE_BEGIN

namespace server::handlers::auth::digest::test {

TEST(DirectivesParser, MandatoryDirectives) {
    const std::string_view directives_str = R"(Digest
username="Mufasa",
realm="testrealm@host.com",
nonce="dcd98b7102dd2f0e8b11d0f600bfb0c093",
uri="/dir/index.html",
response="6629fae49393a05397450978507c4ef1"
)";
    Parser parser;
    ContextFromClient auth_context;
    EXPECT_NO_THROW(auth_context = parser.ParseAuthInfo(directives_str));

    EXPECT_EQ(auth_context.username, "Mufasa");
    EXPECT_EQ(auth_context.realm, "testrealm@host.com");
    EXPECT_EQ(auth_context.nonce, "dcd98b7102dd2f0e8b11d0f600bfb0c093");
    EXPECT_EQ(auth_context.uri, "/dir/index.html");
    EXPECT_EQ(auth_context.response, "6629fae49393a05397450978507c4ef1");
}

TEST(DirectivesParser, WithPartialOptionalDirectives) {
    const std::string_view directives_str = R"(Digest
username="Mufasa",
realm="testrealm@host.com",
nonce="dcd98b7102dd2f0e8b11d0f600bfb0c093",
uri="/dir/index.html",
response="6629fae49393a05397450978507c4ef1",
algorithm=MD5
)";
    Parser parser;
    ContextFromClient auth_context;
    EXPECT_NO_THROW(auth_context = parser.ParseAuthInfo(directives_str));

    EXPECT_EQ(auth_context.username, "Mufasa");
    EXPECT_EQ(auth_context.realm, "testrealm@host.com");
    EXPECT_EQ(auth_context.nonce, "dcd98b7102dd2f0e8b11d0f600bfb0c093");
    EXPECT_EQ(auth_context.uri, "/dir/index.html");
    EXPECT_EQ(auth_context.response, "6629fae49393a05397450978507c4ef1");
    EXPECT_EQ(auth_context.algorithm, "MD5");
    EXPECT_TRUE(auth_context.opaque.empty());
    EXPECT_TRUE(auth_context.nc.empty());
    EXPECT_TRUE(auth_context.cnonce.empty());
    EXPECT_TRUE(auth_context.qop.empty());
    EXPECT_TRUE(auth_context.authparam.empty());
}

TEST(DirectivesParser, WithAllOptionalDirectives) {
    const std::string_view directives_str = R"(Digest
username="Mufasa",
realm="testrealm@host.com",
nonce="dcd98b7102dd2f0e8b11d0f600bfb0c093",
uri="/dir/index.html",
algorithm=MD5,
qop=auth,
nc=00000001,
cnonce="c0ae824f6138e54fb855266ddbda1256",
response="6629fae49393a05397450978507c4ef1",
opaque="5ccc069c403ebaf9f0171e9517f40e41",
auth-param="fictional parameter"
)";
    Parser parser;
    ContextFromClient auth_context;
    EXPECT_NO_THROW(auth_context = parser.ParseAuthInfo(directives_str));

    EXPECT_EQ(auth_context.username, "Mufasa");
    EXPECT_EQ(auth_context.nonce, "dcd98b7102dd2f0e8b11d0f600bfb0c093");
    EXPECT_EQ(auth_context.realm, "testrealm@host.com");
    EXPECT_EQ(auth_context.uri, "/dir/index.html");
    EXPECT_EQ(auth_context.response, "6629fae49393a05397450978507c4ef1");
    EXPECT_EQ(auth_context.algorithm, "MD5");
    EXPECT_EQ(auth_context.opaque, "5ccc069c403ebaf9f0171e9517f40e41");
    EXPECT_EQ(auth_context.nc, "00000001");
    EXPECT_EQ(auth_context.cnonce, "c0ae824f6138e54fb855266ddbda1256");
    EXPECT_EQ(auth_context.qop, "auth");
    EXPECT_EQ(auth_context.authparam, "fictional parameter");
}

TEST(DirectivesParser, MandatoryRealmDirectiveMissing) {
    const std::string_view directives_str = R"(Digest
username="Mufasa",
nonce="dcd98b7102dd2f0e8b11d0f600bfb0c093",
uri="/dir/index.html",
algorithm=MD5,
qop=auth,
nc=00000001,
cnonce="c0ae824f6138e54fb855266ddbda1256",
response="6629fae49393a05397450978507c4ef1",
opaque="5ccc069c403ebaf9f0171e9517f40e41",
auth-param="fictional parameter"
)";
    Parser parser;
    EXPECT_THAT(
        [&] { parser.ParseAuthInfo(directives_str); },
        testing::Throws<MissingDirectivesException>(testing::Property(
            &MissingDirectivesException::GetMissingDirectives,
            testing::UnorderedElementsAre(directives::kRealm)
        ))
    );
}

TEST(DirectivesParser, MultipleMandatoryDirectivesMissing) {
    const std::string_view directives_str = R"(Digest
algorithm=MD5,
qop=auth,
nc=00000001,
cnonce="c0ae824f6138e54fb855266ddbda1256",
response="6629fae49393a05397450978507c4ef1",
opaque="5ccc069c403ebaf9f0171e9517f40e41",
auth-param="fictional parameter"
)";
    Parser parser;
    EXPECT_THAT(
        [&] { parser.ParseAuthInfo(directives_str); },
        Throws<MissingDirectivesException>(testing::Property(
            &MissingDirectivesException::GetMissingDirectives,
            testing::UnorderedElementsAre(
                directives::kRealm,
                directives::kNonce,
                directives::kUri,
                directives::kUsername
            )
        ))
    );
}

TEST(DirectivesParser, CaseInsensitiveAuthScheme) {
    // RFC 7235, 2.1: the auth-scheme token is case insensitive.
    const std::string_view directives_str = R"(digest
username="Mufasa",
realm="testrealm@host.com",
nonce="dcd98b7102dd2f0e8b11d0f600bfb0c093",
uri="/dir/index.html",
response="6629fae49393a05397450978507c4ef1"
)";
    Parser parser;
    ContextFromClient auth_context;
    EXPECT_NO_THROW(auth_context = parser.ParseAuthInfo(directives_str));

    EXPECT_EQ(auth_context.username, "Mufasa");
}

TEST(DirectivesParser, UnsupportedAuthScheme) {
    // Credentials of another auth-scheme must not be read as Digest directives.
    const std::string_view directives_str = R"(Bearer
username="Mufasa",
realm="testrealm@host.com",
nonce="dcd98b7102dd2f0e8b11d0f600bfb0c093",
uri="/dir/index.html",
response="6629fae49393a05397450978507c4ef1"
)";
    Parser parser;
    EXPECT_THROW(parser.ParseAuthInfo(directives_str), ParseException);
}

TEST(DirectivesParser, AuthSchemeWithoutDirectives) {
    // The header is too short to hold the scheme and the separator that follows
    // it, so stripping them must not read past the end of the value.
    const std::string_view directives_str = "Digest";
    Parser parser;
    EXPECT_THROW(parser.ParseAuthInfo(directives_str), ParseException);
}

TEST(DirectivesParser, InvalidHeader) {
    const std::string_view directives_str = R"(Digest
username=="Mufasa",
realm="testrea=lm@host.com",
nonce="dcd98b7102dd2f0e8b11d0f600bfb0c093",
uri="/dir/index.html",
response="6629fae49393a05397450978507c4ef1"
)";
    Parser parser;
    EXPECT_THROW(parser.ParseAuthInfo(directives_str), ParseException);
}

TEST(DirectivesParser, HighBitByteInToken) {
    // A byte >= 0x80 is negative when char is signed. It reaches std::isalnum
    // as a negative int (undefined behavior) unless treated as unsigned char.
    // Such a byte is not a valid token character, so parsing must be rejected.
    std::string directives_str = "Digest \xC3username=\"Mufasa\"";
    Parser parser;
    EXPECT_THROW(parser.ParseAuthInfo(directives_str), ParseException);
}

TEST(DirectivesParser, UnknownDirective) {
    const std::string_view directives_str = R"(Digest
username="Mufasa",
realm="testrealm@host.com",
nonce="dcd98b7102dd2f0e8b11d0f600bfb0c093",
uri="/dir/index.html",
response="6629fae49393a05397450978507c4ef1",
unknown="some-value"
)";
    Parser parser;
    EXPECT_THROW(parser.ParseAuthInfo(directives_str), ParseException);
}

TEST(DirectivesParser, InvalidMandatoryDirective) {
    const std::string_view directives_str = R"(Digest
usergame="Mubasa",
nonce="dcd98b7102dd2f0e8b11d0f600bfb0c093",
uri="/dir/index.html",
algorithm=MD5,
response="6629fae49393a05397450978507c4ef1"
)";
    Parser parser;
    EXPECT_THROW(parser.ParseAuthInfo(directives_str), Exception);
}

TEST(DirectivesParser, DuplicateDirectives) {
    const std::string_view directives_str = R"(Digest
username="Mubasa",
realm="testrealm@host.com",
username="Alex",
nonce="dcd98b7102dd2f0e8b11d0f600bfb0c093",
uri="/dir/index.html",
algorithm=MD5,
response="6629fae49393a05397450978507c4ef1"
)";
    Parser parser;
    EXPECT_THROW(parser.ParseAuthInfo(directives_str), DuplicateDirectiveException);
}

}  // namespace server::handlers::auth::digest::test

USERVER_NAMESPACE_END
