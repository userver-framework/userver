#include <server/server_config.hpp>

#include <userver/formats/parse/common_containers.hpp>
#include <userver/logging/impl/access_tskv_log_field_config.hpp>
#include <userver/server/middlewares/configuration.hpp>
#include <userver/utils/userver_info.hpp>

USERVER_NAMESPACE_BEGIN

namespace server {

ServerConfig Parse(const yaml_config::YamlConfig& value, formats::parse::To<ServerConfig>) {
    const auto extra_fields_config = value["logger_access_tskv_extra_fields"];
    return {
        .listener = value["listener"].As<net::ListenerConfig>(),
        .monitor_listener = value["listener-monitor"].As<std::optional<net::ListenerConfig>>(),
        .logger_access = value["logger_access"].As<std::optional<std::string>>(),
        .logger_access_tskv = value["logger_access_tskv"].As<std::optional<std::string>>(),
        .logger_access_tskv_extra_fields = logging::impl::ParseAccessTskvLogFields(extra_fields_config),
        .max_response_size_in_flight = value["max_response_size_in_flight"].As<std::optional<size_t>>(),
        .server_name = value["server-name"].As<std::string>(utils::GetUserverIdentifier()),
        .set_response_server_hostname = value["set-response-server-hostname"].As<bool>(false),
        .allow_set_response_ratelimited_by = value["allow-set-response-ratelimited-by"].As<bool>(false),
        .middleware_pipeline_builder =
            value["middleware-pipeline-builder"].As<std::string>(middlewares::PipelineBuilder::kName),
    };
}

}  // namespace server

USERVER_NAMESPACE_END
