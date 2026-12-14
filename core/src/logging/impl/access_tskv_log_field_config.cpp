#include <userver/logging/impl/access_tskv_log_field_config.hpp>

#include <stdexcept>
#include <utility>

#include <fmt/format.h>

#include <userver/formats/common/items.hpp>
#include <userver/yaml_config/yaml_config.hpp>

USERVER_NAMESPACE_BEGIN

namespace logging::impl {

std::vector<AccessTskvLogFieldConfig> ParseAccessTskvLogFields(const yaml_config::YamlConfig& value) {
    if (value.IsMissing()) {
        return {};
    }

    value.CheckObject();

    std::vector<AccessTskvLogFieldConfig> fields;
    fields.reserve(value.GetSize());

    for (auto [field_name, field_settings] : formats::common::Items(value)) {
        field_settings.CheckObject();

        if (field_settings.GetSize() != 0) {
            throw std::runtime_error(
                fmt::format("{}: access tskv log extra field settings must be empty", field_settings.GetPath())
            );
        }

        fields.push_back({.field_name = std::move(field_name)});
    }

    return fields;
}

}  // namespace logging::impl

USERVER_NAMESPACE_END
