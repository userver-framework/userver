#include <userver/logging/impl/access_tskv_log_field_config.hpp>

#include <stdexcept>
#include <string>

#include <gmock/gmock.h>

#include <userver/formats/yaml/exception.hpp>
#include <userver/formats/yaml/serialize.hpp>
#include <userver/utest/assert_macros.hpp>
#include <userver/utest/utest.hpp>
#include <userver/yaml_config/yaml_config.hpp>

USERVER_NAMESPACE_BEGIN

namespace logging::impl {

namespace {

yaml_config::YamlConfig MakeConfig(const std::string& yaml) { return {formats::yaml::FromString(yaml), {}}; }

struct InvalidConfigTestCase {
    std::string name;
    std::string yaml;
};

using AccessTskvLogFieldConfigInvalidType = testing::TestWithParam<InvalidConfigTestCase>;

}  // namespace

TEST(AccessTskvLogFieldConfig, MissingSection) {
    const auto config = MakeConfig("{}");

    const auto fields = ParseAccessTskvLogFields(config["logger_access_tskv_extra_fields"]);

    EXPECT_TRUE(fields.empty());
}

TEST(AccessTskvLogFieldConfig, EmptySection) {
    const auto config = MakeConfig("{}");

    const auto fields = ParseAccessTskvLogFields(config);

    EXPECT_TRUE(fields.empty());
}

TEST(AccessTskvLogFieldConfig, FieldsAndOrder) {
    const auto config = MakeConfig(R"(
z_default: {}
a_custom: {}
m_other: {}
)");

    const auto fields = ParseAccessTskvLogFields(config);

    ASSERT_EQ(fields.size(), 3);
    EXPECT_EQ(fields[0].field_name, "z_default");
    EXPECT_EQ(fields[1].field_name, "a_custom");
    EXPECT_EQ(fields[2].field_name, "m_other");
}

TEST(AccessTskvLogFieldConfig, RejectsNonemptyFieldSettings) {
    const auto config = MakeConfig(R"(
custom_field:
    unknown_setting: value
)");

    EXPECT_THAT(
        [&config] { ParseAccessTskvLogFields(config); },
        testing::ThrowsMessage<
            std::runtime_error>(testing::AllOf(testing::HasSubstr("custom_field"), testing::HasSubstr("empty")))
    );
}

TEST_P(AccessTskvLogFieldConfigInvalidType, RejectsInvalidType) {
    const auto config = MakeConfig(GetParam().yaml);

    UEXPECT_THROW(ParseAccessTskvLogFields(config), formats::yaml::TypeMismatchException);
}

INSTANTIATE_TEST_SUITE_P(
    InvalidTypes,
    AccessTskvLogFieldConfigInvalidType,
    testing::Values(
        InvalidConfigTestCase{"SectionNull", "null"},
        InvalidConfigTestCase{"SectionScalar", "value"},
        InvalidConfigTestCase{"SectionArray", "[]"},
        InvalidConfigTestCase{"FieldNull", "custom_field: null"},
        InvalidConfigTestCase{"FieldScalar", "custom_field: value"},
        InvalidConfigTestCase{"FieldArray", "custom_field: []"}
    ),
    [](const testing::TestParamInfo<InvalidConfigTestCase>& info) { return info.param.name; }
);

}  // namespace logging::impl

USERVER_NAMESPACE_END
