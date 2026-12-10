#include <chrono>
#include <string>
#include <string_view>

#include <userver/formats/yaml.hpp>
#include <userver/utest/utest.hpp>
#include <userver/yaml_config/yaml_config.hpp>

#include <ydb/impl/config.hpp>
#include <ydb/impl/connection.hpp>
#include <ydb/impl/secdist.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

ydb::impl::TableSettings ParseTableSettings(std::string_view yaml) {
    const yaml_config::YamlConfig config{formats::yaml::FromString(std::string{yaml}), {}};
    return ydb::impl::ParseTableSettings(config, ydb::impl::secdist::DatabaseSettings{});
}

UTEST(YdbConfig, DeferredSessionCreationEnabled) {
    const auto settings = ParseTableSettings("use_deferred_session_creation: true");
    EXPECT_TRUE(settings.use_deferred_session_creation);

    const auto query_settings = ydb::impl::MakeQuerySettings(settings);
    EXPECT_TRUE(query_settings.SessionPoolSettings_.UseDeferredSessionCreation_);
}

UTEST(YdbConfig, GrpcChannelCloseTimeoutAcceptsZero) {
    const yaml_config::YamlConfig config{
        formats::yaml::FromString("endpoint: localhost:2136\ndatabase: /local\ngrpc-channel-close-timeout: 0ms"),
        {}
    };

    const auto settings = ydb::impl::ParseDriverSettings(config, {}, nullptr);

    EXPECT_EQ(settings.grpc_channel_close_timeout, std::chrono::milliseconds{0});
}

}  // namespace

USERVER_NAMESPACE_END
