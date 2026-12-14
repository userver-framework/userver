#include <userver/logging/impl/access_tskv_log_extra_registry.hpp>

#include <cstddef>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <gmock/gmock.h>

#include <userver/logging/access_tskv_log_extra.hpp>
#include <userver/logging/access_tskv_log_key.hpp>
#include <userver/logging/impl/access_tskv_log_field_config.hpp>
#include <userver/logging/impl/logger_base.hpp>
#include <userver/utest/assert_macros.hpp>
#include <userver/utest/utest.hpp>
#include <userver/utils/impl/internal_tag.hpp>

USERVER_NAMESPACE_BEGIN

namespace logging::impl {

namespace {

std::vector<AccessTskvLogFieldConfig> MakeFieldConfigs(std::size_t count) {
    std::vector<AccessTskvLogFieldConfig> configs;
    configs.reserve(count);

    for (std::size_t index = 0; index < count; ++index) {
        configs.push_back({.field_name = fmt::format("field_{}", index)});
    }

    return configs;
}

struct InvalidFieldNameTestCase {
    std::string name;
    std::string field_name;
    std::string error_keyword;
};

struct SkipFieldsTestCase {
    std::string name;
    std::vector<std::string_view> skip_fields;
    std::string expected;
};

using AccessTskvLogExtraRegistryInvalidName = testing::TestWithParam<InvalidFieldNameTestCase>;
using AccessTskvLogExtraRegistrySkipFields = testing::TestWithParam<SkipFieldsTestCase>;

}  // namespace

TEST(AccessTskvLogField, AppendsToString) {
    std::string destination{"tskv\tstatus=200"};

    SerializeAccessTskvLogField(destination, "\tfield\\=name=", "value\t\\text");

    EXPECT_EQ(destination, "tskv\tstatus=200\tfield\\=name=value\\t\\\\text");
}

TEST(AccessTskvLogExtraRegistry, DefaultConstructor) {
    const AccessTskvLogExtraRegistry access_tskv_registry;

    const auto key = access_tskv_registry.GetFieldKey("custom_field");

    EXPECT_TRUE(key.IsUnknown());
}

TEST(AccessTskvLogExtraRegistry, EmptyConfiguration) {
    const AccessTskvLogExtraRegistry access_tskv_registry{std::vector<AccessTskvLogFieldConfig>{}};
    const AccessTskvLogExtra extra;
    TextLogItem item{"tskv\tstatus=200"};

    access_tskv_registry.AppendFields(item, extra);

    EXPECT_EQ(std::string_view{item.log_line}, "tskv\tstatus=200");
}

TEST(AccessTskvLogExtraRegistry, FieldKeysFollowConfigOrder) {
    const AccessTskvLogExtraRegistry access_tskv_registry{{
        {.field_name = "z\tdefault=\\field"},
        {.field_name = "a_custom"},
        {.field_name = "m_other"},
    }};

    const auto default_key = access_tskv_registry.GetFieldKey("z\tdefault=\\field");
    const auto custom_key = access_tskv_registry.GetFieldKey("a_custom");
    const auto other_key = access_tskv_registry.GetFieldKey("m_other");

    EXPECT_FALSE(default_key.IsUnknown());
    EXPECT_EQ(default_key.GetEscapedFieldName(utils::impl::InternalTag{}), "\tz\\tdefault\\=\\\\field=");
    EXPECT_EQ(default_key.GetFieldIndex(utils::impl::InternalTag{}), 0);
    EXPECT_FALSE(custom_key.IsUnknown());
    EXPECT_EQ(custom_key.GetEscapedFieldName(utils::impl::InternalTag{}), "\ta_custom=");
    EXPECT_EQ(custom_key.GetFieldIndex(utils::impl::InternalTag{}), 1);
    EXPECT_FALSE(other_key.IsUnknown());
    EXPECT_EQ(other_key.GetEscapedFieldName(utils::impl::InternalTag{}), "\tm_other=");
    EXPECT_EQ(other_key.GetFieldIndex(utils::impl::InternalTag{}), 2);
}

TEST(AccessTskvLogExtraRegistry, UnknownFieldKey) {
    const AccessTskvLogExtraRegistry access_tskv_registry{{{.field_name = "custom_field"}}};

    const auto key = access_tskv_registry.GetFieldKey("Custom_field");

    EXPECT_TRUE(key.IsUnknown());
    EXPECT_EQ(key.GetEscapedFieldName(utils::impl::InternalTag{}), "\tcustom_field=");
    EXPECT_EQ(key.GetFieldIndex(utils::impl::InternalTag{}), std::numeric_limits<std::size_t>::max());
}

TEST(AccessTskvLogKey, MoveConstructorInvalidatesSource) {
    const AccessTskvLogExtraRegistry access_tskv_registry{{{.field_name = "custom_field"}}};
    auto source = access_tskv_registry.GetFieldKey("custom_field");
    AccessTskvLogExtra source_extra;
    AccessTskvLogExtra destination_extra;
    TextLogItem defaults;

    const AccessTskvLogKey destination{std::move(source)};
    source_extra.AddField(source, "ignored");
    destination_extra.AddField(destination, "value");
    access_tskv_registry.AppendFields(defaults, source_extra);

    EXPECT_TRUE(source.IsUnknown());
    EXPECT_TRUE(source_extra.GetString(utils::impl::InternalTag{}).empty());
    EXPECT_EQ(destination_extra.GetString(utils::impl::InternalTag{}), "\tcustom_field=value");
    EXPECT_EQ(std::string_view{defaults.log_line}, "\tcustom_field=-");
}

TEST(AccessTskvLogKey, MoveAssignmentInvalidatesSource) {
    const AccessTskvLogExtraRegistry access_tskv_registry{{{.field_name = "custom_field"}}};
    auto source = access_tskv_registry.GetFieldKey("custom_field");
    auto destination = access_tskv_registry.GetFieldKey("unknown");
    AccessTskvLogExtra source_extra;
    AccessTskvLogExtra destination_extra;
    TextLogItem defaults;

    destination = std::move(source);
    source_extra.AddField(source, "ignored");
    destination_extra.AddField(destination, "value");
    access_tskv_registry.AppendFields(defaults, source_extra);

    EXPECT_TRUE(source.IsUnknown());
    EXPECT_TRUE(source_extra.GetString(utils::impl::InternalTag{}).empty());
    EXPECT_EQ(destination_extra.GetString(utils::impl::InternalTag{}), "\tcustom_field=value");
    EXPECT_EQ(std::string_view{defaults.log_line}, "\tcustom_field=-");
}

TEST(AccessTskvLogKey, SelfMoveAssignmentPreservesKey) {
    const AccessTskvLogExtraRegistry access_tskv_registry{{{.field_name = "custom_field"}}};
    auto key = access_tskv_registry.GetFieldKey("custom_field");
    auto& alias = key;
    AccessTskvLogExtra extra;

    key = std::move(alias);
    extra.AddField(key, "value");

    EXPECT_FALSE(key.IsUnknown());
    EXPECT_EQ(extra.GetString(utils::impl::InternalTag{}), "\tcustom_field=value");
}

TEST_P(AccessTskvLogExtraRegistryInvalidName, RejectsInvalidName) {
    const auto& test_case = GetParam();
    const std::vector<AccessTskvLogFieldConfig> configs{{.field_name = test_case.field_name}};

    UEXPECT_THROW_MSG(AccessTskvLogExtraRegistry{configs}, std::runtime_error, test_case.error_keyword);
}

INSTANTIATE_TEST_SUITE_P(
    InvalidNames,
    AccessTskvLogExtraRegistryInvalidName,
    testing::Values(
        InvalidFieldNameTestCase{"Empty", "", "empty"},
        InvalidFieldNameTestCase{"Uppercase", "customField", "lowercase"}
    ),
    [](const testing::TestParamInfo<InvalidFieldNameTestCase>& info) { return info.param.name; }
);

TEST(AccessTskvLogExtraRegistry, RejectsReservedNames) {
    const std::vector<AccessTskvLogFieldConfig> reserved_first{
        {.field_name = "tskv"},
        {.field_name = "custom_field"},
        {.field_name = "another_field"},
    };
    const std::vector<AccessTskvLogFieldConfig> reserved_middle{
        {.field_name = "custom_field"},
        {.field_name = "timestamp"},
        {.field_name = "another_field"},
    };
    const std::vector<AccessTskvLogFieldConfig> reserved_last{
        {.field_name = "custom_field"},
        {.field_name = "another_field"},
        {.field_name = "request_time"},
    };

    EXPECT_THAT(
        [&] { AccessTskvLogExtraRegistry{reserved_first}; },
        testing::ThrowsMessage<
            std::runtime_error>(testing::AllOf(testing::HasSubstr("tskv"), testing::HasSubstr("reserved")))
    );
    EXPECT_THAT(
        [&] { AccessTskvLogExtraRegistry{reserved_middle}; },
        testing::ThrowsMessage<
            std::runtime_error>(testing::AllOf(testing::HasSubstr("timestamp"), testing::HasSubstr("reserved")))
    );
    EXPECT_THAT(
        [&] { AccessTskvLogExtraRegistry{reserved_last}; },
        testing::ThrowsMessage<
            std::runtime_error>(testing::AllOf(testing::HasSubstr("request_time"), testing::HasSubstr("reserved")))
    );
}

TEST(AccessTskvLogExtraRegistry, TooManyFields) {
    const auto configs = MakeFieldConfigs(AccessTskvLogExtra::kMaxFields + 1);

    EXPECT_THAT(
        [&] { AccessTskvLogExtraRegistry{configs}; },
        testing::ThrowsMessage<std::runtime_error>(testing::AllOf(
            testing::HasSubstr(fmt::format("{}", configs.size())),
            testing::HasSubstr(fmt::format("{}", AccessTskvLogExtra::kMaxFields))
        ))
    );
}

TEST(AccessTskvLogExtraRegistry, MaximumFieldCount) {
    const auto configs = MakeFieldConfigs(AccessTskvLogExtra::kMaxFields);

    UEXPECT_NO_THROW(AccessTskvLogExtraRegistry{configs});
}

TEST(AccessTskvLogExtraRegistry, AppendsEscapedDefault) {
    const AccessTskvLogExtraRegistry access_tskv_registry{{{.field_name = "custom=field"}}};
    const AccessTskvLogExtra extra;
    TextLogItem item{"tskv"};

    access_tskv_registry.AppendFields(item, extra);

    EXPECT_EQ(std::string_view{item.log_line}, "tskv\tcustom\\=field=-");
}

TEST_P(AccessTskvLogExtraRegistrySkipFields, SkipsSelectedFields) {
    const auto& test_case = GetParam();
    const AccessTskvLogExtraRegistry access_tskv_registry{{{.field_name = "skipped"}, {.field_name = "kept"}}};
    AccessTskvLogExtra extra;
    TextLogItem item{"tskv"};

    for (const auto field_name : test_case.skip_fields) {
        extra.AddField(access_tskv_registry.GetFieldKey(field_name), "explicit");
    }

    access_tskv_registry.AppendFields(item, extra);

    EXPECT_EQ(std::string_view{item.log_line}, test_case.expected);
}

INSTANTIATE_TEST_SUITE_P(
    SkipFields,
    AccessTskvLogExtraRegistrySkipFields,
    testing::Values(
        SkipFieldsTestCase{"Partial", {"skipped"}, "tskv\tkept=-"},
        SkipFieldsTestCase{"All", {"skipped", "kept"}, "tskv"}
    ),
    [](const testing::TestParamInfo<SkipFieldsTestCase>& info) { return info.param.name; }
);

}  // namespace logging::impl

USERVER_NAMESPACE_END
