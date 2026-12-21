#include <userver/utils/statistics/graphite.hpp>

#include <string_view>

#include <gtest/gtest.h>

#include <userver/utils/statistics/labels.hpp>
#include <userver/utils/statistics/writer.hpp>

USERVER_NAMESPACE_BEGIN

namespace utils::statistics {

TEST(MetricsGraphite, NulByteInLabelValueIsReplaced) {
    const auto write_metric = [](Writer& writer) {
        writer["timings"].ValueWithLabels(1, LabelView{"tenant", std::string_view{"a\0b", 3}});
    };

    const auto result = ToGraphiteFormat(write_metric);

    EXPECT_TRUE(result.starts_with("timings;tenant=a_b 1 ")) << result;
}

}  // namespace utils::statistics

USERVER_NAMESPACE_END
