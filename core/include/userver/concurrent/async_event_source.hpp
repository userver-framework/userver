#pragma once

/// @file userver/concurrent/async_event_source.hpp
/// @brief @copybrief concurrent::AsyncEventSource

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <typeinfo>
#include <utility>

#include <userver/utils/impl/internal_tag.hpp>
#include <userver/utils/resource_scopes.hpp>

USERVER_NAMESPACE_BEGIN

namespace concurrent {

/// Uniquely identifies a subscription (usually the callback method owner) for
/// AsyncEventSource
class FunctionId final {
public:
    constexpr FunctionId() = default;

    template <typename Class>
    explicit FunctionId(Class* obj)
        : FunctionId(obj, typeid(Class))
    {}

    explicit operator bool() const;

    bool operator==(const FunctionId& other) const;

    struct Hash final {
        std::size_t operator()(FunctionId id) const noexcept;
    };

private:
    FunctionId(void* ptr, const std::type_info& type);

    void* ptr_{nullptr};
    const std::type_info* type_{nullptr};
};

/// @ingroup userver_concurrency
///
/// @brief The read-only side of an event channel. Events are delivered to
/// listeners in a strict FIFO order, i.e. only after the event was processed
/// a new event may appear for processing, same listener is never called
/// concurrently.
template <typename... Args>
class AsyncEventSource {
public:
    using Function = std::function<void(Args... args)>;

    virtual ~AsyncEventSource() = default;

    /// @brief Subscribes to updates from this event source
    ///
    /// The listener won't be called immediately.
    ///
    /// Example usage:
    /// @snippet core/src/concurrent/async_event_channel_test.cpp  AddListener sample
    ///
    /// Subscription starts after @ref utils::ResourceScopeStorage::AfterConstruction.
    /// Events sent before that are not delivered to the listener.
    /// Unsubscribe runs in @ref utils::ResourceScopeStorage::BeforeDestruction.
    /// This event source must outlive the resource scopes.
    ///
    /// @param scopes storage that owns the subscription lifetime.
    /// See @ref resource_scopes_parameter "where to obtain scopes".
    /// @param obj the subscriber, which is the owner of the listener method, and
    /// is also used as the unique identifier of the subscription for this
    /// AsyncEventSource
    /// @param name the name of the subscriber, for diagnostic purposes
    /// @param func the listener method, usually called `On<DataName>Update`, e.g.
    /// `OnConfigUpdate` or `OnCacheUpdate`
    ///
    /// ## Possible races when using AddListener
    ///
    /// Manually processing the current value and subscribing in separate steps introduces a race. The following
    /// pseudocode assumes that `scopes` is already active:
    ///
    /// ```cpp
    /// OnCacheUpdate(cache.Get());
    /// source.AddListener(scopes, this, "cache-listener", &MyClass::OnCacheUpdate);
    /// ```
    /// An update between reading the cache and subscribing is missed. Reversing the order also introduces a race:
    ///
    /// ```cpp
    /// source.AddListener(scopes, this, "cache-listener", &MyClass::OnCacheUpdate);
    /// OnCacheUpdate(cache.Get());
    /// ```
    /// The event callback may run concurrently with the manual call, possibly processing the same cache value twice.
    ///
    /// To process the current value and then listen to updates, use `UpdateAndListen` on the concrete data source, e.g.
    /// @ref components::CachingComponentBase::UpdateAndListen. If only @ref concurrent::AsyncEventChannel is available,
    /// use @ref concurrent::AsyncEventChannel::DoUpdateAndListen.
    template <class Class>
    void AddListener(
        utils::ResourceScopeStorage& scopes,
        Class* obj,
        std::string_view name,
        void (Class::*func)(Args...)
    ) {
        AddListener(scopes, FunctionId(obj), name, [obj, func](Args... args) { (obj->*func)(args...); });
    }

    /// @brief A type-erased version of @ref concurrent::AsyncEventSource::AddListener.
    /// @param scopes storage that owns the subscription lifetime.
    /// See @ref resource_scopes_parameter "where to obtain scopes".
    /// @param id the unique identifier of the subscription
    /// @param name the name of the subscriber, for diagnostic purposes
    /// @param func the callback used for event notifications
    void AddListener(utils::ResourceScopeStorage& scopes, FunctionId id, std::string_view name, Function&& func) {
        scopes.Register([this, id, name = std::string{name}, func = std::move(func)]() mutable {
            DoAddListener(id, name, std::move(func));
            return AsyncEventSubscriberScope(utils::impl::InternalTag{}, *this, id);
        });
    }

protected:
    class [[nodiscard]] AsyncEventSubscriberScope final {
    public:
        AsyncEventSubscriberScope(utils::impl::InternalTag, AsyncEventSource& source, FunctionId id) noexcept
            : source_(&source),
              id_(id)
        {}

        AsyncEventSubscriberScope(const AsyncEventSubscriberScope&) = delete;
        AsyncEventSubscriberScope(AsyncEventSubscriberScope&& other) noexcept
            : source_(std::exchange(other.source_, nullptr)), id_(other.id_) {}
        AsyncEventSubscriberScope& operator=(const AsyncEventSubscriberScope&) = delete;
        AsyncEventSubscriberScope& operator=(AsyncEventSubscriberScope&&) = delete;
        ~AsyncEventSubscriberScope() {
            if (source_) {
                source_->RemoveListener(id_);
            }
        }

    private:
        AsyncEventSource* source_;
        FunctionId id_;
    };

    /// @brief Registers @a func as the listener for @a id.
    virtual void DoAddListener(FunctionId id, std::string_view name, Function&& func) = 0;

    /// @brief Removes the listener for @a id when its subscription scope is destroyed.
    virtual void RemoveListener(FunctionId id) noexcept = 0;
};

}  // namespace concurrent

USERVER_NAMESPACE_END
