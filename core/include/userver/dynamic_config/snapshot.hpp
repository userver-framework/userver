#pragma once

/// @file userver/dynamic_config/snapshot.hpp
/// @brief @copybrief dynamic_config::Snapshot

#include <any>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <userver/compiler/impl/lifetime.hpp>
#include <userver/dynamic_config/impl/snapshot.hpp>
#include <userver/dynamic_config/impl/to_json.hpp>
#include <userver/dynamic_config/registered_config_meta.hpp>
#include <userver/formats/json_fwd.hpp>
#include <userver/utils/fast_pimpl.hpp>

USERVER_NAMESPACE_BEGIN

namespace dynamic_config {

/// Opaque schema hash supplied by code generation. userver does not calculate it.
struct SchemaHash final {
    constexpr SchemaHash() = default;

    constexpr explicit SchemaHash(std::string_view value)
        : value(value)
    {}

    std::string_view value;
};

/// A strong typedef for usage in dynamic_config::Key constructors.
struct DefaultAsJsonString final {
    constexpr explicit DefaultAsJsonString(std::string_view json_string);

    std::string_view json_string;
};

/// @brief Explicitly opts out of schema hash metadata for a config item.
/// Use only when the selected config source discovers configs by name and
/// supports missing schema hashes, or for local tests. The standard
/// @ref components::DynamicConfigClientUpdater supports this path.
/// @warning An updater that skips registrations with an empty
/// @ref dynamic_config::RegisteredConfigMeta::schema_hash will not subscribe to
/// this item. Prefer a generated @ref dynamic_config::Key or pass the same
/// config's generated `GetSchemaHash()` result to a handwritten key.
/// @see @ref dynamic_config_schema_hash for checking a source's contract.
struct NoSchemaHash final {
    constexpr explicit NoSchemaHash() = default;
};

/// A config name-value pair for usage in dynamic_config::Key constructors.
struct ConfigDefault final {
#ifndef ARCADIA_ROOT
    /// @deprecated Pass a generated @ref dynamic_config::SchemaHash with a JSON
    /// default, or explicitly opt out using @ref dynamic_config::NoSchemaHash.
    template <typename T>
    [[deprecated(
        "Missing config schema hash. Use dynamic config code generation. "
        "Schema-based config sources may omit this config from subscriptions, leaving it at its default value. "
        "Use NoSchemaHash{} only when intentionally targeting a config source that supports hashless configs, "
        "such as open-source integrations or tests."
    )]]
    ConfigDefault(std::string_view name, const T& value);
#endif

    /// @brief Creates a typed default explicitly omitting schema hash metadata.
    template <typename T, typename Tag>
    requires std::is_same_v<Tag, NoSchemaHash>
    ConfigDefault(std::string_view name, const T& value, Tag);

#ifndef ARCADIA_ROOT
    /// @deprecated Pass a generated @ref dynamic_config::SchemaHash, or
    /// explicitly opt out using @ref dynamic_config::NoSchemaHash.
    [[deprecated(
        "Missing config schema hash. Use dynamic config code generation. "
        "Schema-based config sources may omit this config from subscriptions, leaving it at its default value. "
        "Use NoSchemaHash{} only when intentionally targeting a config source that supports hashless configs, "
        "such as open-source integrations or tests."
    )]]
    ConfigDefault(std::string_view name, DefaultAsJsonString default_json);
#endif

    /// @brief Creates a JSON default explicitly omitting schema hash metadata.
    template <typename Tag>
    requires std::is_same_v<Tag, NoSchemaHash>
    ConfigDefault(std::string_view name, DefaultAsJsonString default_json, Tag);

    /// @warning The schema hash must be supplied by code generation. userver
    /// treats it as an opaque value and does not calculate it.
    ConfigDefault(std::string_view name, DefaultAsJsonString default_json, SchemaHash schema_hash);

    std::string_view name;
    std::string default_json;
    std::string schema_hash;
};

/// A tag type for usage in dynamic_config::Key constructors.
struct ConstantConfig final {
    constexpr explicit ConstantConfig() = default;
};

/// @brief A config key is a unique identifier for a config variable
/// @see @ref dynamic_config_key for declarations with schema metadata.
template <typename Variable>
class Key final {
public:
    /// The type of the parsed config variable.
    using VariableType = Variable;

    using JsonParser = Variable (*)(const formats::json::Value&);
    using DocsMapParser = Variable (*)(const DocsMap&);

#ifndef ARCADIA_ROOT
    /// @brief The constructor for a trivial `VariableType`, e.g. `bool`, integer,
    /// `double`, `string`. The default is passed by value.
    ///
    /// @deprecated Pass a generated @ref dynamic_config::SchemaHash, or
    /// explicitly opt out using @ref dynamic_config::NoSchemaHash.
    [[deprecated(
        "Missing config schema hash. Use dynamic config code generation. "
        "Schema-based config sources may omit this config from subscriptions, leaving it at its default value. "
        "Use NoSchemaHash{} only when intentionally targeting a config source that supports hashless configs, "
        "such as open-source integrations or tests."
    )]]
    Key(std::string_view name, const VariableType& default_value);
#endif

    /// @brief Creates a key with a typed default explicitly omitting schema
    /// hash metadata. See @ref dynamic_config::NoSchemaHash for source requirements.
    /// @snippet core/src/dynamic_config/config_test.cpp key bool
    template <typename Tag>
    requires std::is_same_v<Tag, NoSchemaHash>
    Key(std::string_view name, const VariableType& default_value, Tag);

    /// @brief The constructor for a trivial `VariableType` with schema metadata.
    /// @param name configuration variable name.
    /// @param default_value value used when the variable is absent.
    /// @param schema_hash Opaque schema hash.
    /// @warning The schema hash must be supplied by code generation. userver
    /// treats it as an opaque value and does not calculate it.
    Key(std::string_view name, const VariableType& default_value, SchemaHash schema_hash);

#ifndef ARCADIA_ROOT
    /// @brief The constructor for a non-trivial `VariableType`. The default is
    /// passed as a JSON string.
    ///
    /// Uses formats::json::Value `Parse` customization point function to parse
    /// `VariableType`.
    ///
    /// @deprecated Pass a generated @ref dynamic_config::SchemaHash, or
    /// explicitly opt out using @ref dynamic_config::NoSchemaHash.
    [[deprecated(
        "Missing config schema hash. Use dynamic config code generation. "
        "Schema-based config sources may omit this config from subscriptions, leaving it at its default value. "
        "Use NoSchemaHash{} only when intentionally targeting a config source that supports hashless configs, "
        "such as open-source integrations or tests."
    )]]
    Key(std::string_view name, DefaultAsJsonString default_json);
#endif

    /// @brief Creates a key with a JSON default explicitly omitting schema hash
    /// metadata. Uses the @ref formats::json::Value `Parse` customization point.
    /// @snippet core/src/dynamic_config/config_test.cpp struct config cpp
    template <typename Tag>
    requires std::is_same_v<Tag, NoSchemaHash>
    Key(std::string_view name, DefaultAsJsonString default_json, Tag);

    /// @brief The constructor for a non-trivial `VariableType` with schema metadata.
    /// @param name configuration variable name.
    /// @param default_json JSON representation of the default value.
    /// @param schema_hash Opaque schema hash.
    /// @warning The schema hash must be supplied by code generation. userver
    /// treats it as an opaque value and does not calculate it.
    /// @snippet core/src/cache/cache_config.cpp key with schema hash
    Key(std::string_view name, DefaultAsJsonString default_json, SchemaHash schema_hash);

#ifndef ARCADIA_ROOT
    /// @brief The constructor that provides a special parser from JSON.
    /// @warning Prefer the constructors above whenever possible.
    /// @details Can be used when generic `Parse` is not applicable. Sometimes
    /// used to add validation, e.g. minimum, maximum, string pattern, etc.
    /// @deprecated Pass a generated @ref dynamic_config::SchemaHash, or
    /// explicitly opt out using @ref dynamic_config::NoSchemaHash.
    [[deprecated(
        "Missing config schema hash. Use dynamic config code generation. "
        "Schema-based config sources may omit this config from subscriptions, leaving it at its default value. "
        "Use NoSchemaHash{} only when intentionally targeting a config source that supports hashless configs, "
        "such as open-source integrations or tests."
    )]]
    Key(std::string_view name, JsonParser parser, DefaultAsJsonString default_json);
#endif

    /// @brief Creates a key with a custom JSON parser explicitly omitting schema
    /// hash metadata. See @ref dynamic_config::NoSchemaHash for source requirements.
    template <typename Tag>
    requires std::is_same_v<Tag, NoSchemaHash>
    Key(std::string_view name, JsonParser parser, DefaultAsJsonString default_json, Tag);

    /// @brief The constructor with a custom JSON parser and schema metadata.
    /// @param name config variable name
    /// @param parser custom JSON parser for the variable
    /// @param default_json default value as a JSON string
    /// @param schema_hash Opaque schema hash.
    ///        Stored in the global registry and retrievable via
    ///        dynamic_config::impl::GetRegisteredConfigsMeta() as
    ///        dynamic_config::RegisteredConfigMeta::schema_hash.
    /// @warning The schema hash must be supplied by code generation. userver
    /// treats it as an opaque value and does not calculate it.
    Key(std::string_view name, JsonParser parser, DefaultAsJsonString default_json, SchemaHash schema_hash);

    /// @brief The constructor that parses multiple JSON config items
    /// into a single C++ object.
    ///
    /// To register schema metadata for the JSON config items, pass the generated
    /// `variable_namespace::GetSchemaHash()` to each ConfigDefault.
    /// @warning Prefer to use a separate `Key` per JSON config item and use the
    /// constructors above whenever possible.
    template <std::size_t N>
    Key(DocsMapParser parser, const ConfigDefault (&default_json_map)[N]);

    /// Creates a config that always has the same value.
    Key(ConstantConfig, VariableType value);

    /// @cond
    Key(impl::InternalTag, std::string_view name);

    Key(impl::InternalTag, DocsMapParser parser);
    /// @endcond

    Key(const Key&) noexcept = delete;
    Key& operator=(const Key&) noexcept = delete;

    /// @returns the name of the single registered config item, or the explicit
    /// name of an internal derived key. Calling this for a key with zero or
    /// multiple config items and no explicit internal name is an invariant violation.
    std::string_view GetName() const noexcept;

    /// Parses the config. Useful only in some very niche scenarios. The config
    /// value should be typically be retrieved from dynamic_config::Snapshot,
    /// which is obtained from components::DynamicConfig in production or from
    /// dynamic_config::StorageMock in unit tests.
    VariableType Parse(const DocsMap& docs_map) const;

private:
    friend struct impl::ConfigIdGetter;

    const impl::ConfigId id_;
};

/// @brief The shared snapshot of
/// @ref scripts/docs/en/userver/dynamic_config.md "dynamic configs". Cheap to
/// copy, even cheaper to move. Thread safe, not updated with new dynamic
/// config values in background (it's a snapshot!).
///
/// When a config update comes in via new `DocsMap`, configs of all
/// the registered types are constructed and stored in `Config`. After that
/// the `DocsMap` is dropped.
///
/// Config types are automatically registered if they are used
/// somewhere in the program.
///
/// ## Usage example:
/// @snippet core/src/components/component_sample_test.cpp  Sample user component runtime config read
class Snapshot final {
public:
    Snapshot(const Snapshot&);
    Snapshot& operator=(const Snapshot&);

    Snapshot(Snapshot&&) noexcept;
    Snapshot& operator=(Snapshot&&) noexcept;

    ~Snapshot();

    /// Used to access individual configs in the type-safe config map
    template <typename VariableType>
    const VariableType& operator[](const Key<VariableType>& key) const& USERVER_IMPL_LIFETIME_BOUND;

    /// Used to access individual configs in the type-safe config map
    template <typename VariableType>
    const VariableType& operator[](const Key<VariableType>&) &&;

private:
    // for the constructor
    friend class Source;
    friend class impl::StorageData;
    friend struct Diff;

    explicit Snapshot(const impl::StorageData& storage);

    const impl::SnapshotData& GetData() const;

    struct Impl;
    utils::FastPimpl<Impl, 16, 8> impl_;
};

// ========================== Implementation follows ==========================

constexpr DefaultAsJsonString::DefaultAsJsonString(std::string_view json_string)
    : json_string(json_string)
{}

#ifndef ARCADIA_ROOT
template <typename T>
ConfigDefault::ConfigDefault(std::string_view name, const T& value)
    : ConfigDefault(name, value, NoSchemaHash{})
{}
#endif

template <typename T, typename Tag>
requires std::is_same_v<Tag, NoSchemaHash>
ConfigDefault::ConfigDefault(std::string_view name, const T& value, Tag)
    : name(name),
      default_json(impl::ToJsonString(value))
{}

template <typename Tag>
requires std::is_same_v<Tag, NoSchemaHash>
ConfigDefault::ConfigDefault(std::string_view name, DefaultAsJsonString default_json, Tag)
    : ConfigDefault(name, default_json, SchemaHash{})
{}

#ifndef ARCADIA_ROOT
template <typename Variable>
Key<Variable>::Key(std::string_view name, const VariableType& default_value)
    : Key(name, default_value, NoSchemaHash{})
{}
#endif

template <typename Variable>
template <typename Tag>
requires std::is_same_v<Tag, NoSchemaHash>
Key<Variable>::Key(std::string_view name, const VariableType& default_value, Tag)
    : Key(name, default_value, SchemaHash{})
{}

template <typename Variable>
Key<Variable>::Key(std::string_view name, const VariableType& default_value, SchemaHash schema_hash)
    : id_(impl::Register(
          [name = std::string{name}](const auto& docs_map) -> std::any {
              return impl::DocsMapGet(docs_map, name).template As<VariableType>();
          },
          {{.name = std::string{name},
            .schema_hash = std::string{schema_hash.value},
            .default_as_json_string = impl::ToJsonString(default_value)}}
      ))
{}

#ifndef ARCADIA_ROOT
template <typename Variable>
Key<Variable>::Key(std::string_view name, DefaultAsJsonString default_json)
    : Key(name, default_json, NoSchemaHash{})
{}
#endif

template <typename Variable>
template <typename Tag>
requires std::is_same_v<Tag, NoSchemaHash>
Key<Variable>::Key(std::string_view name, DefaultAsJsonString default_json, Tag)
    : Key(name, default_json, SchemaHash{})
{}

template <typename Variable>
Key<Variable>::Key(std::string_view name, DefaultAsJsonString default_json, SchemaHash schema_hash)
    : id_(impl::Register(
          [name = std::string{name}](const auto& docs_map) -> std::any {
              return impl::DocsMapGet(docs_map, name).template As<VariableType>();
          },
          {{.name = std::string{name},
            .schema_hash = std::string{schema_hash.value},
            .default_as_json_string = std::string{default_json.json_string}}}
      ))
{}

#ifndef ARCADIA_ROOT
template <typename Variable>
Key<Variable>::Key(std::string_view name, JsonParser parser, DefaultAsJsonString default_json)
    : Key(name, parser, default_json, NoSchemaHash{})
{}
#endif

template <typename Variable>
template <typename Tag>
requires std::is_same_v<Tag, NoSchemaHash>
Key<Variable>::Key(std::string_view name, JsonParser parser, DefaultAsJsonString default_json, Tag)
    : Key(name, parser, default_json, SchemaHash{})
{}

template <typename Variable>
Key<Variable>::Key(std::string_view name, JsonParser parser, DefaultAsJsonString default_json, SchemaHash schema_hash)
    : id_(impl::Register(
          [name = std::string{name}, parser](const auto& docs_map) -> std::any {
              return parser(impl::DocsMapGet(docs_map, name));
          },
          {{.name = std::string{name},
            .schema_hash = std::string{schema_hash.value},
            .default_as_json_string = std::string{default_json.json_string}}}
      ))
{}

template <typename Variable>
template <std::size_t N>
Key<Variable>::Key(DocsMapParser parser, const ConfigDefault (&default_json_map)[N])
    : id_([parser, &default_json_map] {
          std::vector<impl::ConfigMetadata> config_metadata;
          config_metadata.reserve(N);
          for (const auto& config_default : default_json_map) {
              config_metadata.push_back({
                  .name = std::string{config_default.name},
                  .schema_hash = config_default.schema_hash,
                  .default_as_json_string = config_default.default_json,
              });
          }
          return impl::Register(
              [parser](const DocsMap& docs_map) -> std::any { return parser(docs_map); },
              std::move(config_metadata)
          );
      }())
{}

template <typename Variable>
Key<Variable>::Key(ConstantConfig /*tag*/, VariableType value)
    : id_(impl::Register([value = std::move(value)](const DocsMap& /*unused*/) { return value; }, {}))
{}

template <typename Variable>
Key<Variable>::Key(impl::InternalTag, std::string_view name)
    : id_(impl::RegisterInternal(
          std::string{name},
          [name = std::string{name}](const auto& docs_map) -> std::any {
              return impl::DocsMapGet(docs_map, name).template As<VariableType>();
          }
      ))
{}

template <typename Variable>
Key<Variable>::Key(impl::InternalTag, DocsMapParser parser)
    : id_(impl::RegisterInternal(
          std::string{},
          [parser](const DocsMap& docs_map) -> std::any { return parser(docs_map); }
      ))
{}

template <typename VariableType>
std::string_view Key<VariableType>::GetName() const noexcept {
    return impl::GetName(id_);
}

template <typename VariableType>
VariableType Key<VariableType>::Parse(const DocsMap& docs_map) const {
    return std::any_cast<VariableType>(impl::MakeConfig(id_, docs_map));
}

template <typename VariableType>
const VariableType& Snapshot::operator[](const Key<VariableType>& key) const& USERVER_IMPL_LIFETIME_BOUND {
    return GetData().Get<VariableType>(impl::ConfigIdGetter::Get(key));
}

template <typename VariableType>
const VariableType& Snapshot::operator[](const Key<VariableType>&) && {
    static_assert(!sizeof(VariableType), "keep the Snapshot before using, please");
}

}  // namespace dynamic_config

USERVER_NAMESPACE_END
