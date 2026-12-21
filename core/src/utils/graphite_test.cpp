#include <userver/utils/graphite.hpp>

#include <string_view>

#include <gtest/gtest.h>

USERVER_NAMESPACE_BEGIN

namespace utils::graphite {

TEST(Graphite, EscapeNameReplacesNulByte) {
    EXPECT_EQ(EscapeName(std::string_view{"a\0b", 3}), "a_b");
}

}  // namespace utils::graphite

USERVER_NAMESPACE_END
