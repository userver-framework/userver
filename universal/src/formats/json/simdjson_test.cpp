#include <gtest/gtest.h>

#include <simdjson.h>

USERVER_NAMESPACE_BEGIN

TEST(Simdjson, LibraryAvailable) { EXPECT_GT(simdjson::get_available_implementations().size(), 0u); }

USERVER_NAMESPACE_END
