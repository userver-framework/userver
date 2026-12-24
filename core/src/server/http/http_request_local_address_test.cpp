#include <userver/utest/utest.hpp>

#include <fmt/format.h>

#include <userver/engine/io/sockaddr.hpp>
#include <userver/server/http/http_request.hpp>
#include <userver/server/http/http_request_builder.hpp>

USERVER_NAMESPACE_BEGIN

UTEST(HttpRequestLocalAddress, UnspecifiedByDefault) {
    // A request from a transport that provides no local address, e.g. one built without SetLocalAddress().
    const auto request = server::http::HttpRequestBuilder{}.Build();

    const auto& local_address = request->GetLocalAddress();
    EXPECT_EQ(local_address.Domain(), engine::io::AddrDomain::kUnspecified);
    EXPECT_FALSE(local_address.HasPort());
    EXPECT_EQ(fmt::to_string(local_address), "[unknown address]");
}

UTEST(HttpRequestLocalAddress, SetByBuilder) {
    auto local_address = engine::io::Sockaddr::MakeIPv4LoopbackAddress();
    local_address.SetPort(8443);
    auto remote_address = engine::io::Sockaddr::MakeIPv4LoopbackAddress();
    remote_address.SetPort(54321);

    const auto request =
        server::http::HttpRequestBuilder{}.SetRemoteAddress(remote_address).SetLocalAddress(local_address).Build();

    EXPECT_EQ(fmt::to_string(request->GetLocalAddress()), "127.0.0.1:8443");
    EXPECT_EQ(fmt::to_string(request->GetRemoteAddress()), "127.0.0.1:54321");
}

USERVER_NAMESPACE_END
