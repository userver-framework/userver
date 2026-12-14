#pragma once

#include <optional>
#include <string>
#include <vector>

#include <userver/logging/impl/access_tskv_log_field_config.hpp>
#include <userver/yaml_config/yaml_config.hpp>

#include <server/net/listener_config.hpp>

USERVER_NAMESPACE_BEGIN

namespace server {

struct ServerConfig {
    net::ListenerConfig listener;
    std::optional<net::ListenerConfig> monitor_listener;
    std::optional<std::string> logger_access;
    std::optional<std::string> logger_access_tskv;
    std::vector<logging::impl::AccessTskvLogFieldConfig> logger_access_tskv_extra_fields;
    std::optional<size_t> max_response_size_in_flight;
    std::string server_name;
    bool set_response_server_hostname{false};
    bool allow_set_response_ratelimited_by{false};
    std::string middleware_pipeline_builder;
};

ServerConfig Parse(const yaml_config::YamlConfig& value, formats::parse::To<ServerConfig>);

}  // namespace server

USERVER_NAMESPACE_END
