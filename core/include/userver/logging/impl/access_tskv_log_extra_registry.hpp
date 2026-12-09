#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <userver/logging/access_tskv_log_extra.hpp>
#include <userver/logging/access_tskv_log_key.hpp>
#include <userver/logging/impl/access_tskv_log_field_config.hpp>

USERVER_NAMESPACE_BEGIN

namespace logging::impl {

struct TextLogItem;

/// Appends a field using an already escaped name with a leading tab and trailing '='.
void SerializeAccessTskvLogField(
    std::string& destination,
    std::string_view escaped_field_name,
    std::string_view field_value
);

/// Configuration for additional HTTP and gRPC access-log fields.
class AccessTskvLogExtraRegistry final {
public:
    AccessTskvLogExtraRegistry() = default;

    explicit AccessTskvLogExtraRegistry(const std::vector<AccessTskvLogFieldConfig>& field_configs);

    AccessTskvLogKey GetFieldKey(std::string_view field_name) const;

    /// Appends "-" for configured fields that have not been explicitly set.
    void AppendFields(TextLogItem& item, const AccessTskvLogExtra& log_extra) const;

private:
    struct Field {
        std::string field_name;
        AccessTskvLogKey key;
        std::string serialized_default;
    };

    std::vector<Field> fields_;
};

}  // namespace logging::impl

USERVER_NAMESPACE_END
