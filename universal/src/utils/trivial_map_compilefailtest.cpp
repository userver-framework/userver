#include <string>
#include <type_traits>

#include <userver/utils/trivial_map.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

constexpr utils::TrivialBiMap kMapWithStringKey = [](auto selector) {
    // FAILNEXTLINE(First type in Case must be trivially copyable.)
    return selector().Case(std::string{"key"}, 1);
};

constexpr utils::TrivialBiMap kMapWithStringValue = [](auto selector) {
    // FAILNEXTLINE(Second type in Case must be trivially copyable.)
    return selector().Case(1, std::string{"value"});
};

constexpr utils::TrivialSet kSetWithStringType = [](auto selector) {
    // FAILNEXTLINE(Use a string literal)
    return selector().template Type<std::string>();
};

struct WithNonTrivialDestructor {
    ~WithNonTrivialDestructor() {}
};

class WithPrivateDestructor {
    ~WithPrivateDestructor() = default;
};

static_assert(std::is_trivially_copyable_v<WithPrivateDestructor>);
static_assert(!std::is_trivially_destructible_v<WithPrivateDestructor>);

constexpr utils::TrivialBiMap kMapWithNonTriviallyDestructibleKey = [](auto selector) {
    // FAILNEXTLINE(First type in Case must be trivially destructible)
    return selector().template Type<WithPrivateDestructor, int>();
};

constexpr utils::TrivialBiMap kMapWithNonTriviallyDestructibleValue = [](auto selector) {
    // FAILNEXTLINE(Second type in Case must be trivially destructible)
    return selector().template Type<int, WithPrivateDestructor>();
};

constexpr utils::TrivialSet kSetWithNonTriviallyDestructibleType = [](auto selector) {
    // FAILNEXTLINE(First type in Case must be trivially destructible)
    return selector().template Type<WithNonTrivialDestructor>();
};

}  // namespace

USERVER_NAMESPACE_END
