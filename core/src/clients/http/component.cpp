#include <userver/clients/http/component.hpp>

#include <ranges>

#include <userver/clients/http/client_core.hpp>
#include <userver/clients/http/middlewares/component.hpp>
#include <userver/clients/http/middlewares/pipeline_component.hpp>
#include <userver/components/component_config.hpp>
#include <userver/components/component_context.hpp>
#include <userver/dynamic_config/storage/component.hpp>
#include <userver/utils/algo.hpp>
#include <userver/utils/assert.hpp>
#include <userver/yaml_config/merge_schemas.hpp>

#ifndef ARCADIA_ROOT
#include "generated/src/clients/http/component.yaml.hpp"  // Y_IGNORE
#endif

USERVER_NAMESPACE_BEGIN

namespace components {

std::vector<utils::NotNull<clients::http::MiddlewareBase*>> impl::FindMiddlewares(
    middlewares::impl::MiddlewaresMap middlewares_map,
    const components::ComponentContext& context
) {
    const auto& pipeline_component = context.FindComponent<clients::http::MiddlewarePipelineComponent>();
    for (const auto& [name, config] : pipeline_component.GetMiddlewaresConfig().middlewares) {
        middlewares_map.try_emplace(name, config);
    }
    std::vector<clients::http::middlewares::ComponentBase*> components;
    for (const auto& [name, config] : middlewares_map) {
        if (config.enabled) {
            components.push_back(&context.FindComponent<clients::http::middlewares::ComponentBase>(name));
        }
    }
    std::ranges::sort(components, [](const auto& lhs, const auto& rhs) {
        return lhs->GetIndex(utils::impl::InternalTag{}) < rhs->GetIndex(utils::impl::InternalTag{});
    });
    return utils::AsContainer<std::vector<utils::NotNull<
        clients::http::MiddlewareBase*>>>(components | std::views::transform([](const auto& component) {
                                              return &component->GetMiddleware();
                                          }));
}

namespace {

bool ShouldWaitForDynamicConfigs(const ComponentConfig& component_config, const ComponentContext& context) {
    return component_config["wait-for-dynamic-configs"]
        .As<bool>(context.GetComponentName() != HttpClient::kDynamicConfigClientName);
}

std::unique_ptr<clients::http::Client> MakeHttpClient(
    const ComponentConfig& component_config,
    const ComponentContext& context
) {
    auto& core_component = context.FindComponent<
        components::HttpClientCore>(component_config["core-component"].As<std::string>(components::HttpClientCore::kName
    ));
    if (ShouldWaitForDynamicConfigs(component_config, context)) {
        core_component.WaitUntilConfigSet();
    }
    return std::make_unique<clients::http::ClientWithMiddlewares>(
        utils::impl::InternalTag{},
        core_component.GetHttpClientCore(utils::impl::InternalTag{}),
        impl::FindMiddlewares(component_config["middlewares"].As<middlewares::impl::MiddlewaresMap>({}), context),
        component_config["allow-url-userinfo"].As<bool>(false)
            ? clients::http::ClientOptions::kAllowUserInfo
            : clients::http::ClientOptions::kNone
    );
}

}  // namespace

HttpClient::HttpClient(const ComponentConfig& component_config, const ComponentContext& context)
    : ComponentBase(component_config, context),
      http_client_(MakeHttpClient(component_config, context))
{}

HttpClient::HttpClient(
    const ComponentConfig& config,
    const ComponentContext& context,
    std::unique_ptr<clients::http::Client> client
)
    : ComponentBase(config, context),
      http_client_(std::move(client))
{
    UINVARIANT(http_client_, "HTTP client implementation is required");
}

clients::http::Client& HttpClient::GetHttpClient() { return *http_client_; }

yaml_config::Schema HttpClient::GetStaticConfigSchema() {
    return yaml_config::MergeSchemasFromResource<ComponentBase>("src/clients/http/component.yaml");
}

}  // namespace components

USERVER_NAMESPACE_END
