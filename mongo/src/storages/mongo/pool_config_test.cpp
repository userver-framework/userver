#include <gtest/gtest.h>

#include <chrono>

#include <userver/formats/yaml/serialize.hpp>
#include <userver/storages/mongo/exception.hpp>
#include <userver/storages/mongo/pool_config.hpp>
#include <userver/yaml_config/yaml_config.hpp>

USERVER_NAMESPACE_BEGIN

namespace mongo = storages::mongo;

TEST(PoolSettings, ConnectionLifetimeParsingAndValidation) {
    using namespace std::chrono_literals;
    const yaml_config::YamlConfig config{formats::yaml::FromString("max_connection_lifetime: 30"), {}};
    auto settings = config.As<mongo::PoolSettings>();
    ASSERT_EQ(30s, settings.max_connection_lifetime);
    EXPECT_NO_THROW(settings.Validate("test"));
    settings.max_connection_lifetime = 0s;
    EXPECT_THROW(settings.Validate("test"), mongo::InvalidConfigException);
    settings.max_connection_lifetime = -1s;
    EXPECT_THROW(settings.Validate("test"), mongo::InvalidConfigException);
    settings.max_connection_lifetime = 2147483648s;
    EXPECT_THROW(settings.Validate("test"), mongo::InvalidConfigException);
    settings.max_connection_lifetime.reset();
    EXPECT_NO_THROW(settings.Validate("test"));
}

USERVER_NAMESPACE_END
