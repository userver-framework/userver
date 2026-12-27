#include <userver/components/minimal_component_list.hpp>

#include <string>
#include <string_view>

#include <gtest/gtest.h>

#include <userver/components/component_base.hpp>
#include <userver/components/run.hpp>
#include <userver/formats/json/serialize.hpp>
#include <userver/logging/component.hpp>

#include <components/component_list_test.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

double ParseRoundingProbe() {
    // 2^53 + 1 is halfway between two doubles. Only simdjson takes the final fractional digit into account.
    const auto input = "9007199254740993." + std::string(768, '0') + "1";
    return formats::json::FromString(input).As<double>();
}

class JsonFromStringExperimentProbe final : public components::ComponentBase {
public:
    static constexpr std::string_view kName = "json-from-string-experiment-probe";

    JsonFromStringExperimentProbe(
        const components::ComponentConfig& config,
        const components::ComponentContext& context
    )
        : components::ComponentBase(config, context) {
        EXPECT_EQ(ParseRoundingProbe(), 9007199254740994.0);
    }
};

}  // namespace

TEST_F(ComponentList, Minimal) {
    components::RunOnce(components::InMemoryConfig{tests::kMinimalStaticConfig}, components::MinimalComponentList());
}

TEST_F(ComponentList, JsonFromStringExperiment) {
    const auto config = tests::MergeYaml(tests::kMinimalStaticConfig, R"(
# [use-simdjson-parsing]
components_manager:
    userver_experiments:
        use-simdjson-parsing: true
# [use-simdjson-parsing]
    components:
        json-from-string-experiment-probe: {}
)");

    components::RunOnce(
        components::InMemoryConfig{config},
        components::MinimalComponentList().Append<JsonFromStringExperimentProbe>()
    );

    EXPECT_EQ(ParseRoundingProbe(), 9007199254740992.0);
}

using ComponentListDeathTest = ComponentList;

TEST_F(ComponentListDeathTest, DuplicateComponentName) {
    testing::FLAGS_gtest_death_test_style = "threadsafe";

    UEXPECT_DEATH(
        components::RunOnce(
            components::InMemoryConfig{tests::kMinimalStaticConfig},
            components::MinimalComponentList()
                // Already in MinimalComponentList.
                .Append<components::Logging>()
        ),
        "Attempt to add a duplicate component 'logging'"
    );
}

USERVER_NAMESPACE_END
