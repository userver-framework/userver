#pragma once

#include <string>
#include <vector>

#include <userver/yaml_config/fwd.hpp>

USERVER_NAMESPACE_BEGIN

namespace logging::impl {

struct AccessTskvLogFieldConfig {
    std::string field_name;
};

std::vector<AccessTskvLogFieldConfig> ParseAccessTskvLogFields(const yaml_config::YamlConfig& value);

}  // namespace logging::impl

USERVER_NAMESPACE_END
