#include <userver/logging/access_tskv_log_extra.hpp>

#include <utility>

#include <userver/logging/impl/access_tskv_log_extra_registry.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/impl/internal_tag.hpp>

USERVER_NAMESPACE_BEGIN

namespace logging {

AccessTskvLogExtra::AccessTskvLogExtra(AccessTskvLogExtra&& other) noexcept
    : data_(std::move(other.data_)),
      fields_(other.fields_)
{
    other.data_.clear();
    other.fields_.reset();
}

AccessTskvLogExtra& AccessTskvLogExtra::operator=(AccessTskvLogExtra&& other) noexcept {
    if (this != &other) {
        data_ = std::move(other.data_);
        fields_ = other.fields_;
        other.data_.clear();
        other.fields_.reset();
    }

    return *this;
}

void AccessTskvLogExtra::AddField(const AccessTskvLogKey& key, std::string_view value) {
    if (key.IsUnknown()) {
        return;
    }

    const auto index = key.GetFieldIndex(utils::impl::InternalTag{});
    UASSERT(index < kMaxFields);

    if (fields_.test(index)) {
        return;
    }

    std::string serialized_field;
    impl::SerializeAccessTskvLogField(serialized_field, key.GetEscapedFieldName(utils::impl::InternalTag{}), value);
    data_.append(serialized_field);
    fields_.set(index);
}

}  // namespace logging

USERVER_NAMESPACE_END
