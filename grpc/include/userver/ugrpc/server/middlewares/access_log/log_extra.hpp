#pragma once

/// @file userver/ugrpc/server/middlewares/access_log/log_extra.hpp
/// @brief Additional fields for the gRPC server access log.

#include <initializer_list>
#include <string_view>

#include <userver/components/component_fwd.hpp>
#include <userver/logging/access_tskv_log_extra.hpp>
#include <userver/logging/access_tskv_log_key.hpp>

#include <userver/ugrpc/server/call_context.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::server::middlewares::access_log {

/// @brief Returns a key for a configured gRPC access-log field. Resolve it once at component startup.
/// Returns an unknown key if the access-log component is absent or the field is unconfigured.
[[nodiscard]] logging::AccessTskvLogKey GetAccessTskvLogKey(
    const components::ComponentContext& context,
    std::string_view name
);

/// @brief Returns the additional access-tskv fields for this RPC from its storage context.
/// Use keys obtained from @ref ugrpc::server::middlewares::access_log::GetAccessTskvLogKey.
logging::AccessTskvLogExtra& GetAccessTskvLogExtra(CallContextBase& context);

/// @brief Non-owning references to a registered access-log key and its value.
struct AccessLogFieldRef {
    const logging::AccessTskvLogKey& key;
    std::string_view value;
};

/// @brief Adds fields to the access log for this RPC in the order supplied.
/// Keys and values need only remain valid for the duration of this call.
/// Repeated and unknown keys are ignored, as in @ref logging::AccessTskvLogExtra::AddField.
/// @snippet grpc/tests/logging/access_log_test.cpp grpc access tskv log field
void SetAdditionalLogKeys(CallContextBase& context, std::initializer_list<AccessLogFieldRef> fields);

}  // namespace ugrpc::server::middlewares::access_log

USERVER_NAMESPACE_END
