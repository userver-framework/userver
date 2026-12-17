#include <userver/ugrpc/server/middlewares/access_log/component.hpp>

#include <userver/components/component_config.hpp>
#include <userver/components/component_context.hpp>
#include <userver/logging/impl/access_tskv_log_field_config.hpp>
#include <userver/middlewares/groups.hpp>
#include <userver/yaml_config/merge_schemas.hpp>

#include <ugrpc/server/middlewares/access_log/middleware.hpp>

#ifndef ARCADIA_ROOT
#include "generated/src/ugrpc/server/middlewares/access_log/component.yaml.hpp"  // Y_IGNORE
#endif

USERVER_NAMESPACE_BEGIN

namespace ugrpc::server::middlewares::access_log {

namespace {

constexpr char kExtraFieldsOption[] = "logger_access_tskv_extra_fields";

}  // namespace

Component::Component(const components::ComponentConfig& config, const components::ComponentContext& context)
    : MiddlewareFactoryComponentBase(
          config,
          context,
          USERVER_NAMESPACE::middlewares::MiddlewareDependencyBuilder()
              .InGroup<USERVER_NAMESPACE::middlewares::groups::Logging>()
      ),
      logging_component_(context.FindComponent<components::Logging>()),
      access_tskv_registry_(logging::impl::ParseAccessTskvLogFields(config[kExtraFieldsOption]))
{}

std::shared_ptr<const MiddlewareBase> Component::CreateMiddleware(
    const ServiceInfo&,
    const yaml_config::YamlConfig& middleware_config
) const {
    const auto logger_name = middleware_config["access-tskv-logger"].As<std::string>();
    return std::make_shared<Middleware>(Settings{
        .access_tskv_logger = logging_component_.GetTextLogger(logger_name),
        .access_tskv_registry = access_tskv_registry_,
    });
}

yaml_config::Schema Component::GetMiddlewareConfigSchema() const {
    auto schema = GetStaticConfigSchema();
    // Field keys are shared by all services that use this factory.
    schema.properties->erase(kExtraFieldsOption);
    return schema;
}

yaml_config::Schema Component::GetStaticConfigSchema() {
    return yaml_config::MergeSchemasFromResource<
        MiddlewareFactoryComponentBase>("src/ugrpc/server/middlewares/access_log/component.yaml");
}

}  // namespace ugrpc::server::middlewares::access_log

USERVER_NAMESPACE_END
