#include <userver/logging/impl/access_tskv_log_extra_registry.hpp>

#include <algorithm>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <utility>

#include <fmt/format.h>

#include <userver/logging/impl/logger_base.hpp>
#include <userver/utils/encoding/tskv.hpp>
#include <userver/utils/impl/internal_tag.hpp>

USERVER_NAMESPACE_BEGIN

namespace logging::impl {

namespace {

// Keep in sync with all standard fields used in either HTTP or gRPC access-TSKV logs,
// including the TSKV marker. See server::http::HttpRequest::WriteAccessTskvLog and
// ugrpc::server::impl::FormatLogMessage.
constexpr std::string_view kReservedFieldNames[]{
    "tskv",
    "timestamp",
    "timezone",
    "status",
    "protocol",
    "method",
    "request",
    "referer",
    "cookies",
    "user_agent",
    "vhost",
    "ip",
    "x_forwarded_for",
    "x_real_ip",
    "upstream_http_x_yarequestid",
    "http_host",
    "remote_addr",
    "request_time",
    "upstream_response_time",
    "request_body",
    "grpc_status",
    "grpc_status_code",
};

void ValidateFieldName(std::string_view name) {
    if (name.empty()) {
        throw std::runtime_error("Invalid access tskv log extra field: name must not be empty");
    }
    if (std::ranges::any_of(name, [](char ch) { return ch >= 'A' && ch <= 'Z'; })) {
        throw std::runtime_error(fmt::format("Invalid access tskv log extra field '{}': name must be lowercase", name));
    }
    if (std::ranges::find(kReservedFieldNames, name) != std::ranges::end(kReservedFieldNames)) {
        throw std::runtime_error(fmt::format(
            "Invalid access tskv log extra field '{}': name is reserved for a standard access-log field",
            name
        ));
    }
}

}  // namespace

void SerializeAccessTskvLogField(
    std::string& destination,
    std::string_view escaped_field_name,
    std::string_view field_value
) {
    destination.append(escaped_field_name);
    utils::encoding::EncodeTskv(destination, field_value, utils::encoding::EncodeTskvMode::kValue);
}

AccessTskvLogExtraRegistry::AccessTskvLogExtraRegistry(const std::vector<AccessTskvLogFieldConfig>& field_configs) {
    if (field_configs.size() > AccessTskvLogExtra::kMaxFields) {
        throw std::runtime_error(fmt::format(
            "Invalid access tskv log extra fields: at most {} fields are supported, got {}",
            AccessTskvLogExtra::kMaxFields,
            field_configs.size()
        ));
    }

    fields_.reserve(field_configs.size());

    for (const auto& field_config : field_configs) {
        ValidateFieldName(field_config.field_name);

        AccessTskvLogKey key{utils::impl::InternalTag{}, field_config.field_name, fields_.size()};
        std::string serialized_default;
        SerializeAccessTskvLogField(serialized_default, key.GetEscapedFieldName(utils::impl::InternalTag{}), "-");
        fields_.push_back({
            .field_name = field_config.field_name,
            .key = std::move(key),
            .serialized_default = std::move(serialized_default),
        });
    }
}

AccessTskvLogKey AccessTskvLogExtraRegistry::GetFieldKey(std::string_view field_name) const {
    for (const auto& field : fields_) {
        if (field.field_name == field_name) {
            return field.key;
        }
    }

    return AccessTskvLogKey{utils::impl::InternalTag{}, field_name, std::numeric_limits<std::size_t>::max()};
}

void AccessTskvLogExtraRegistry::AppendFields(TextLogItem& item, const AccessTskvLogExtra& log_extra) const {
    for (const auto& field : fields_) {
        if (!log_extra.HasField(field.key)) {
            item.log_line.append(field.serialized_default);
        }
    }
}

}  // namespace logging::impl

USERVER_NAMESPACE_END
