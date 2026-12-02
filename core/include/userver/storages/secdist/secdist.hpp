#pragma once

/// @file userver/storages/secdist/secdist.hpp
/// @brief @copybrief storages::secdist::SecdistConfig

#include <any>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <typeindex>
#include <vector>

#include <userver/concurrent/async_event_source.hpp>
#include <userver/engine/task/task_processor_fwd.hpp>
#include <userver/formats/json/value.hpp>
#include <userver/rcu/rcu.hpp>
#include <userver/storages/secdist/provider.hpp>
#include <userver/utils/fast_pimpl.hpp>
#include <userver/utils/resource_scopes_fwd.hpp>

USERVER_NAMESPACE_BEGIN

/// Credentials storage
namespace storages::secdist {

class SecdistConfig;

namespace detail {

template <typename T>
class SecdistModule final {
public:
    static const T& Get(const SecdistConfig& config);
    static std::any Factory(const formats::json::Value& data) { return T(data); }

private:
    static std::size_t index;
};

}  // namespace detail

/// Secdist file format
enum class SecdistFormat {
    kJson,
    kYaml,
    kYamlConfig,
};

/// @ingroup userver_clients
///
/// @brief Client to retrieve credentials from the components::Secdist.
///
/// ## Example usage:
///
/// Declare a type that would work with the credentials:
///
/// @snippet core/src/storages/secdist/secdist_test.cpp UserPasswords
///
/// Fill the components::Secdist `config` from file with the secure data:
///
/// @snippet core/src/storages/secdist/secdist_test.cpp Secdist Usage Sample - json
///
/// Retrieve SecdistConfig from components::Secdist and get the type from it:
///
/// @snippet core/src/storages/secdist/secdist_test.cpp Secdist Usage Sample - SecdistConfig
///
/// Json with secure data can also be loaded from environment variable with name defined in `environment_secrets_key`.
/// Sample variable value: `{"user-passwords":{"username":"password","another username":"another password"}}`.
/// It has the same format as data from file.
/// If both sources are presented, data from environment variable will be merged with data from file
/// (json objects will be merged, duplicate fields of other types will be overridden by data from environment variable).
class SecdistConfig final {
public:
    struct Settings {
        SecdistProvider* provider{nullptr};
        std::chrono::milliseconds update_period{std::chrono::milliseconds::zero()};
    };

    SecdistConfig();
    explicit SecdistConfig(const Settings& settings);

    template <typename T>
    static std::size_t Register(std::function<std::any(const formats::json::Value&)>&& factory) {
        return Register(std::move(factory));
    }

    template <typename T>
    const T& Get() const {
        return detail::SecdistModule<T>::Get(*this);
    }

private:
    void Init(const formats::json::Value& doc);

    static std::size_t Register(std::function<std::any(const formats::json::Value&)>&& factory);
    const std::any& Get(const std::type_index& type, std::size_t index) const;

    template <typename T>
    friend class detail::SecdistModule;

    std::vector<std::any> configs_;
};

/// @ingroup userver_clients
///
/// @brief Client to retrieve credentials from the components::Secdist and to
/// subscribe to their updates.
class Secdist final {
public:
    explicit Secdist(SecdistConfig::Settings settings);
    ~Secdist();

    /// Returns secdist data loaded on service start.
    /// Does not support secdist updating during service work.
    const storages::secdist::SecdistConfig& Get() const;

    /// Returns fresh secdist data (from last update).
    /// Supports secdist updating during service work.
    rcu::ReadablePtr<storages::secdist::SecdistConfig> GetSnapshot() const;

    /// Subscribes to secdist updates using a member function, named
    /// `OnSecdistUpdate` by convention. Also immediately invokes the function
    /// with the current secdist data.
    ///
    /// Further updates are delivered after @ref utils::ResourceScopeStorage::AfterConstruction, including those updates
    /// that arrived before it. Unsubscribe runs in @ref utils::ResourceScopeStorage::BeforeDestruction.
    ///
    /// @param scopes storage that owns the subscription lifetime.
    /// See @ref resource_scopes_parameter "where to obtain scopes".
    /// @param obj object on which to invoke the callback.
    /// @param name subscriber name.
    /// @param func member function to invoke.
    template <typename Class>
    void UpdateAndListen(
        utils::ResourceScopeStorage& scopes,
        Class* obj,
        std::string_view name,
        void (Class::*func)(const storages::secdist::SecdistConfig& secdist)
    );

#ifndef ARCADIA_ROOT
    /// @overload
    /// @deprecated Use the overload that takes @ref utils::ResourceScopeStorage.
    ///
    /// Store the returned scope as a member and call `Unsubscribe` explicitly.
    template <typename Class>
    concurrent::AsyncEventSubscriberScope UpdateAndListen(
        Class* obj,
        std::string_view name,
        void (Class::*func)(const storages::secdist::SecdistConfig& secdist)
    );
#endif

    bool IsPeriodicUpdateEnabled() const noexcept;

private:
    using EventSource = concurrent::AsyncEventSource<const SecdistConfig&>;

#ifndef ARCADIA_ROOT
    concurrent::AsyncEventSubscriberScope DoUpdateAndListen(
        concurrent::FunctionId id,
        std::string_view name,
        EventSource::Function&& func
    );
#endif

    void DoUpdateAndListen(
        utils::ResourceScopeStorage& scopes,
        concurrent::FunctionId id,
        std::string_view name,
        EventSource::Function&& func
    );

    class Impl;
    utils::FastPimpl<Impl, 1280, 16> impl_;
};

template <typename Class>
void Secdist::UpdateAndListen(
    utils::ResourceScopeStorage& scopes,
    Class* obj,
    std::string_view name,
    void (Class::*func)(const storages::secdist::SecdistConfig& secdist)
) {
    DoUpdateAndListen(scopes, concurrent::FunctionId(obj), name, [obj, func](const SecdistConfig& config) {
        (obj->*func)(config);
    });
}

#ifndef ARCADIA_ROOT
template <typename Class>
concurrent::AsyncEventSubscriberScope Secdist::UpdateAndListen(
    Class* obj,
    std::string_view name,
    void (Class::*func)(const storages::secdist::SecdistConfig& secdist)
) {
    return DoUpdateAndListen(concurrent::FunctionId(obj), name, [obj, func](const SecdistConfig& config) {
        (obj->*func)(config);
    });
}
#endif

namespace detail {

template <typename T>
const T& SecdistModule<T>::Get(const SecdistConfig& config) {
    return std::any_cast<const T&>(config.Get(typeid(T), index));
}

template <typename T>
std::size_t SecdistModule<T>::index = SecdistConfig::Register<T>(&SecdistModule<T>::Factory);

}  // namespace detail

}  // namespace storages::secdist

USERVER_NAMESPACE_END
