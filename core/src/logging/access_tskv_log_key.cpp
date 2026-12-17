#include <userver/logging/access_tskv_log_key.hpp>

#include <userver/utils/encoding/tskv.hpp>
#include <userver/utils/impl/internal_tag.hpp>

USERVER_NAMESPACE_BEGIN

namespace logging {

AccessTskvLogKey::AccessTskvLogKey(utils::impl::InternalTag, std::string_view field_name, std::size_t field_index)
    : escaped_field_name_("\t"),
      field_index_(field_index)
{
    utils::encoding::EncodeTskv(escaped_field_name_, field_name, utils::encoding::EncodeTskvMode::kKey);
    escaped_field_name_.push_back('=');
}

AccessTskvLogKey::AccessTskvLogKey(AccessTskvLogKey&& other) noexcept
    : escaped_field_name_(std::move(other.escaped_field_name_)),
      field_index_(std::exchange(other.field_index_, kUnknownIndex))
{}

AccessTskvLogKey AccessTskvLogKey::CreateUnknown(std::string_view field_name) {
    return AccessTskvLogKey{utils::impl::InternalTag{}, field_name, kUnknownIndex};
}

}  // namespace logging

USERVER_NAMESPACE_END
