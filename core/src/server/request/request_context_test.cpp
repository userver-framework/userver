#include <userver/server/request/request_context.hpp>

#include <memory>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include <userver/utest/assert_macros.hpp>
#include <userver/utest/utest.hpp>
#include <userver/utils/impl/internal_tag.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

using server::request::RequestContext;
using server::request::StorageContext;

static_assert(!std::is_move_constructible_v<RequestContext>);

const utils::AnyStorageDataTag<StorageContext, int> kNumber;
const utils::AnyStorageDataTag<StorageContext, int> kOtherNumber;

struct NonMovableData final {
    explicit NonMovableData(int value)
        : value(value)
    {}
    NonMovableData(const NonMovableData&) = delete;
    NonMovableData(NonMovableData&&) = delete;

    int value;
};

struct alignas(64) OveralignedData final {
    int value;
};

const utils::AnyStorageDataTag<StorageContext, std::unique_ptr<OveralignedData>> kOveralignedData;
const utils::AnyStorageDataTag<StorageContext, NonMovableData> kNonMovable;

}  // namespace

TEST(RequestContext, TaggedData) {
    server::request::RequestContext context;
    const auto& const_context = context;
    static_assert(std::is_same_v<decltype(context.GetData(kNumber)), int&>);
    static_assert(std::is_same_v<decltype(const_context.GetData(kNumber)), const int&>);
    static_assert(std::is_same_v<decltype(context.GetDataOptional(kNumber)), int*>);
    static_assert(std::is_same_v<decltype(const_context.GetDataOptional(kNumber)), const int*>);
    static_assert(noexcept(context.GetDataOptional(kNumber)));
    static_assert(noexcept(const_context.GetDataOptional(kNumber)));
    static_assert(noexcept(context.EraseData(kNumber)));

    EXPECT_EQ(context.GetDataOptional(kNumber), nullptr);
    EXPECT_EQ(const_context.GetDataOptional(kNumber), nullptr);
    UEXPECT_THROW(context.GetData(kNumber), std::runtime_error);

    auto& number = context.SetData(kNumber, 42);
    context.EmplaceData(kOtherNumber, 7);
    EXPECT_EQ(&number, context.GetDataOptional(kNumber));
    EXPECT_EQ(const_context.GetData(kNumber), 42);
    EXPECT_EQ(const_context.GetData(kOtherNumber), 7);
    UEXPECT_THROW(context.SetData(kNumber, 8), std::runtime_error);
    UEXPECT_THROW(context.EmplaceData(kOtherNumber, 8), std::runtime_error);
    EXPECT_EQ(const_context.GetData(kNumber), 42);
    EXPECT_EQ(const_context.GetData(kOtherNumber), 7);
    number = 84;
    EXPECT_EQ(const_context.GetData(kNumber), 84);

    context.EraseData(kNumber);
    context.EraseData(kNumber);
    EXPECT_EQ(const_context.GetDataOptional(kNumber), nullptr);
    EXPECT_EQ(const_context.GetData(kOtherNumber), 7);
    context.EmplaceData(kNumber, 21);
    EXPECT_EQ(const_context.GetData(kNumber), 21);
}

TEST(RequestContext, CopiesLvalue) {
    RequestContext context;
    int value = 42;

    context.SetData(kNumber, value);
    value = 84;

    EXPECT_EQ(context.GetData(kNumber), 42);
}

TEST(RequestContext, TaggedConstructionAndMove) {
    RequestContext context;
    context.SetData(kOveralignedData, std::make_unique<OveralignedData>(42));
    auto& data = context.EmplaceData(kNonMovable, 21);

    RequestContext moved(utils::impl::InternalTag{}, std::move(context));
    EXPECT_EQ(&data, moved.GetDataOptional(kNonMovable));
    EXPECT_EQ(std::as_const(moved).GetData(kNonMovable).value, 21);
    const auto& overaligned_data = moved.GetData(kOveralignedData);
    ASSERT_TRUE(overaligned_data);
    EXPECT_EQ(overaligned_data->value, 42);
}

USERVER_NAMESPACE_END
