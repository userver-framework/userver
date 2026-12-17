#include <userver/logging/access_tskv_log_extra.hpp>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

#include <userver/logging/access_tskv_log_key.hpp>
#include <userver/utest/utest.hpp>
#include <userver/utils/impl/internal_tag.hpp>

USERVER_NAMESPACE_BEGIN

namespace logging {

namespace {

using namespace std::string_view_literals;

AccessTskvLogKey MakeKey(std::string_view field_name, std::size_t field_index) {
    return {utils::impl::InternalTag{}, field_name, field_index};
}

}  // namespace

TEST(AccessTskvLogExtra, InitiallyEmpty) {
    const auto key = MakeKey("field", 0);

    const AccessTskvLogExtra extra;

    EXPECT_TRUE(extra.GetString(utils::impl::InternalTag{}).empty());
    EXPECT_FALSE(extra.HasField(key));
}

TEST(AccessTskvLogExtra, EscapesField) {
    const auto key = MakeKey("explicit=field", 0);
    AccessTskvLogExtra extra;

    extra.AddField(key, "explicit\t\n\r\0\\value"sv);

    EXPECT_EQ(extra.GetString(utils::impl::InternalTag{}), "\texplicit\\=field=explicit\\t\\n\\r\\0\\\\value");
    EXPECT_TRUE(extra.HasField(key));
}

TEST(AccessTskvLogExtra, KeepsFirstValue) {
    const auto key = MakeKey("field", 0);
    AccessTskvLogExtra extra;
    extra.AddField(key, "first");

    extra.AddField(key, "second");

    EXPECT_EQ(extra.GetString(utils::impl::InternalTag{}), "\tfield=first");
}

TEST(AccessTskvLogExtra, PreservesEmptyValue) {
    const auto key = MakeKey("field", 0);
    AccessTskvLogExtra extra;

    extra.AddField(key, "");

    EXPECT_EQ(extra.GetString(utils::impl::InternalTag{}), "\tfield=");
    EXPECT_TRUE(extra.HasField(key));
}

TEST(AccessTskvLogKey, CreateUnknown) {
    const auto key = AccessTskvLogKey::CreateUnknown("missing=field");
    ASSERT_TRUE(key.IsUnknown());
    EXPECT_EQ(key.GetEscapedFieldName(utils::impl::InternalTag{}), "\tmissing\\=field=");

    AccessTskvLogExtra extra;
    extra.AddField(key, "value");

    EXPECT_TRUE(extra.GetString(utils::impl::InternalTag{}).empty());
    EXPECT_FALSE(extra.HasField(key));
}

TEST(AccessTskvLogExtra, TracksAddedFields) {
    const auto first_key = MakeKey("first", 0);
    const auto missing_key = MakeKey("missing", 1);
    const auto last_key = MakeKey("last", AccessTskvLogExtra::kMaxFields - 1);
    AccessTskvLogExtra extra;

    extra.AddField(first_key, "first_value");
    extra.AddField(last_key, "last_value");

    EXPECT_TRUE(extra.HasField(first_key));
    EXPECT_FALSE(extra.HasField(missing_key));
    EXPECT_TRUE(extra.HasField(last_key));
    EXPECT_EQ(extra.GetString(utils::impl::InternalTag{}), "\tfirst=first_value\tlast=last_value");
}

TEST(AccessTskvLogExtra, MoveConstructorEmptiesSource) {
    const auto key = MakeKey("field", 0);
    AccessTskvLogExtra source;
    source.AddField(key, "original");

    const AccessTskvLogExtra destination{std::move(source)};
    const std::string moved_from_data = source.GetString(utils::impl::InternalTag{});
    const bool moved_from_has_field = source.HasField(key);
    source.AddField(key, "reused");

    EXPECT_EQ(destination.GetString(utils::impl::InternalTag{}), "\tfield=original");
    EXPECT_TRUE(destination.HasField(key));
    EXPECT_TRUE(moved_from_data.empty());
    EXPECT_FALSE(moved_from_has_field);
    EXPECT_EQ(source.GetString(utils::impl::InternalTag{}), "\tfield=reused");
    EXPECT_TRUE(source.HasField(key));
}

TEST(AccessTskvLogExtra, MoveAssignmentReplacesFieldsAndEmptiesSource) {
    const auto source_key = MakeKey("source", 0);
    const auto old_key = MakeKey("old", 1);
    AccessTskvLogExtra source;
    source.AddField(source_key, "original");
    AccessTskvLogExtra destination;
    destination.AddField(old_key, "old_value");

    destination = std::move(source);
    const std::string moved_from_data = source.GetString(utils::impl::InternalTag{});
    const bool moved_from_has_field = source.HasField(source_key);
    source.AddField(source_key, "reused");

    EXPECT_EQ(destination.GetString(utils::impl::InternalTag{}), "\tsource=original");
    EXPECT_TRUE(destination.HasField(source_key));
    EXPECT_FALSE(destination.HasField(old_key));
    EXPECT_TRUE(moved_from_data.empty());
    EXPECT_FALSE(moved_from_has_field);
    EXPECT_EQ(source.GetString(utils::impl::InternalTag{}), "\tsource=reused");
    EXPECT_TRUE(source.HasField(source_key));
}

TEST(AccessTskvLogExtra, SelfMoveAssignmentPreservesFields) {
    const auto key = MakeKey("field", 0);
    AccessTskvLogExtra extra;
    extra.AddField(key, "value");
    auto& alias = extra;

    extra = std::move(alias);

    EXPECT_EQ(extra.GetString(utils::impl::InternalTag{}), "\tfield=value");
    EXPECT_TRUE(extra.HasField(key));
}

}  // namespace logging

USERVER_NAMESPACE_END
