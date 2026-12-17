#include <userver/ugrpc/server/middlewares/access_log/log_extra.hpp>

#include <userver/components/component_context.hpp>

#include <ugrpc/server/middlewares/access_log/middleware.hpp>
#include <userver/ugrpc/server/middlewares/access_log/component.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::server::middlewares::access_log {

logging::AccessTskvLogKey GetAccessTskvLogKey(const components::ComponentContext& context, std::string_view name) {
    if (const auto* component = context.FindComponentOptional<Component>()) {
        return component->access_tskv_registry_.GetFieldKey(name);
    }
    return logging::AccessTskvLogKey::CreateUnknown(name);
}

logging::AccessTskvLogExtra& GetAccessTskvLogExtra(CallContextBase& context) {
    auto& storage = context.GetStorageContext();
    if (auto* extra = storage.GetOptional(kAccessTskvLogExtraTag)) {
        return *extra;
    }
    return storage.Emplace(kAccessTskvLogExtraTag);
}

void SetAdditionalLogKeys(CallContextBase& context, std::initializer_list<AccessLogFieldRef> fields) {
    if (fields.size() == 0) {
        return;
    }

    auto& extra = GetAccessTskvLogExtra(context);
    for (const auto& field : fields) {
        extra.AddField(field.key, field.value);
    }
}

}  // namespace ugrpc::server::middlewares::access_log

USERVER_NAMESPACE_END
