#pragma once

#include <optional>
#include <type_traits>

#include <userver/chaotic/exception.hpp>
#include <userver/formats/json/value.hpp>
#include <userver/utils/string_literal.hpp>

USERVER_NAMESPACE_BEGIN

namespace chaotic {

template <typename DescriptorType>
using TypeOfDescriptor = decltype(formats::json::Value{}.As<DescriptorType>());

template <typename DescriptorType>
struct Required {
    using Value = TypeOfDescriptor<DescriptorType>;
    using Descriptor = DescriptorType;
};

template <typename DescriptorType>
struct Optional {
    using Value = std::optional<TypeOfDescriptor<DescriptorType>>;
    using Descriptor = DescriptorType;
};

template <typename Descriptor, typename Result, bool IsRequired, bool IsNullable, typename Value>
Result ParseObjectField(const Value& field, Result default_value = {}) {
    if constexpr (IsRequired) {
        field.CheckNotMissing();
    } else if (field.IsMissing()) {
        return default_value;
    }
    if constexpr (IsNullable) {
        if (field.IsNull()) {
            return std::nullopt;
        }
    }
    return field.template As<Descriptor>();
}

namespace impl {

struct DefaultedTraits {
    // Older Clang versions do not reliably match reference non-type template arguments in a specialization.
    template <typename T>
    static constexpr bool kIsDefaulted = requires { requires std::is_same_v<T, typename T::DefaultedType>; };
};

}  // namespace impl

template <typename DescriptorType, typename T, const T& Default>
struct Defaulted {
    using Value = TypeOfDescriptor<DescriptorType>;
    using Descriptor = DescriptorType;

    static constexpr const T& DefaultValue = Default;

    /// @brief Returns the default by reference or invokes the default function and forwards its result.
    static constexpr decltype(auto) GetDefaultValue() {
        if constexpr (std::is_function_v<T>) {
            return Default();
        } else {
            return (Default);
        }
    }

private:
    friend struct impl::DefaultedTraits;

    using DefaultedType = Defaulted;
};

/// @brief Field with a default supplied by a function called when the field is absent.
template <typename DescriptorType, auto& DefaultGetter>
requires std::is_function_v<std::remove_reference_t<decltype(DefaultGetter)>>
using DefaultedLazy = Defaulted<DescriptorType, std::remove_reference_t<decltype(DefaultGetter)>, DefaultGetter>;

template <typename T>
struct IsDefaulted : std::bool_constant<impl::DefaultedTraits::kIsDefaulted<T>> {};

template <
    typename StructType,
    typename ModeDescriptor,
    typename ModeDescriptor::Value(StructType::*FieldMemberPtr),
    const utils::StringLiteral& RawName>
struct Field final {
    using Struct = StructType;
    using ModeDescriptorType = ModeDescriptor;
    using Descriptor = typename ModeDescriptor::Descriptor;
    using FieldType = typename ModeDescriptor::Value;
    static constexpr const utils::StringLiteral& Name = RawName;
};

struct UnknownFields {
    struct Ignore {};

    struct StoreJson {};

    struct Forbid {};

    template <typename T>
    struct StoreTyped {
        using Type = T;
    };
};

/// @brief SAX descriptor for an aggregate initialized from its parsed fields.
/// @details List the fields from the first aggregate element in declaration order, without gaps.
/// Unlisted trailing members retain their default initialization.
template <typename StructType, typename Unknown, typename... Fields>
struct Object final {};

}  // namespace chaotic

USERVER_NAMESPACE_END
