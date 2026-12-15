#pragma once

/// @file userver/server/request/request_context.hpp
/// @brief @copybrief server::request::RequestContext

#include <cstddef>
#include <stdexcept>
#include <string_view>
#include <utility>

#include <userver/compiler/impl/lifetime.hpp>
#include <userver/dynamic_config/fwd.hpp>
#include <userver/logging/access_tskv_log_extra.hpp>
#include <userver/server/request/storage_context.hpp>
#include <userver/utils/fast_pimpl.hpp>
#include <userver/utils/impl/internal_tag.hpp>
#include <userver/utils/statistics/labels.hpp>

USERVER_NAMESPACE_BEGIN

namespace server::request {

namespace impl {
class InternalRequestContext;
}

/// @brief Stores request-specific data during request processing.
///
/// For example: you can store some data in `HandleRequestThrow()` method
/// and access this data in `GetResponseDataForLogging()` method.
///
/// Use typed tags to store and retrieve per-request custom data.
///
/// The context can be used to pass data between middleware, authentication
/// checkers, handlers, and logging hooks.
/// Pass the context by reference during request processing.
///
/// ## Example usage:
///
/// Define a shared tag in a header:
/// @snippet samples/postgres_auth/auth_bearer.hpp  request context tag
///
/// Store the value in an authentication checker:
/// @snippet samples/postgres_auth/auth_bearer.cpp  request context store
///
/// Read it in a handler:
/// @snippet samples/postgres_auth/postgres_service.cpp  request context read
class RequestContext final {
public:
    RequestContext();

    /// @cond
    RequestContext(utils::impl::InternalTag, RequestContext&& other) noexcept;
    /// @endcond

    RequestContext(const RequestContext&) = delete;
    ~RequestContext();

    /// @brief Returns the dynamic config snapshot captured at the start of HTTP request processing.
    ///
    /// The snapshot is available in the initial section of HTTP middlewares (before the `Next()` call), and in request
    /// logging hooks. It is reset before calling a streaming handler. For non-streaming HTTP handlers, the snapshot is
    /// available for the entire duration of request handling, including response logging hooks. For WebSocket handlers,
    /// it is available during the HTTP handshake and reset before calling `Handle()`.
    ///
    /// @throws std::logic_error if the snapshot has not been initialized or has already been reset.
    const dynamic_config::Snapshot& GetInitialDynamicConfig() const USERVER_IMPL_LIFETIME_BOUND;

    /// @brief Stores data under the tag if no value was previously stored.
    /// @returns Reference to the stored data.
    /// @throws std::runtime_error if data for the tag is already stored.
    template <typename Data>
    Data& SetData(const utils::AnyStorageDataTag<StorageContext, Data>& tag, Data data) USERVER_IMPL_LIFETIME_BOUND;

    /// @brief Emplaces data under the tag if no value was previously stored.
    /// @returns Reference to the stored data.
    /// @throws std::runtime_error if data for the tag is already stored.
    template <typename Data, typename... Args>
    Data& EmplaceData(const utils::AnyStorageDataTag<StorageContext, Data>& tag, Args&&... args)
        USERVER_IMPL_LIFETIME_BOUND;

    /// @returns Stored data for the tag.
    /// @throws std::runtime_error if no data was stored.
    template <typename Data>
    Data& GetData(const utils::AnyStorageDataTag<StorageContext, Data>& tag) USERVER_IMPL_LIFETIME_BOUND;

    /// @returns Read-only access to stored data for the tag.
    /// @throws std::runtime_error if no data was stored.
    template <typename Data>
    const Data& GetData(const utils::AnyStorageDataTag<StorageContext, Data>& tag) const USERVER_IMPL_LIFETIME_BOUND;

    /// @returns Pointer to stored data for the tag or nullptr if absent.
    template <typename Data>
    Data* GetDataOptional(const utils::AnyStorageDataTag<StorageContext, Data>& tag
    ) noexcept USERVER_IMPL_LIFETIME_BOUND;

    /// @returns Read-only pointer to stored data for the tag or nullptr if absent.
    template <typename Data>
    const Data* GetDataOptional(const utils::AnyStorageDataTag<StorageContext, Data>& tag
    ) const noexcept USERVER_IMPL_LIFETIME_BOUND;

    /// @brief Erases data for the tag. Erasing an empty slot is harmless.
    template <typename Data>
    void EraseData(const utils::AnyStorageDataTag<StorageContext, Data>& tag) noexcept;

    /// @brief Set the metrics shard (path + labels) for this request.
    /// When set, handler metrics will be accumulated on a new subpath "http.handler.path.*"
    /// and the provided labels would be set to each metric
    /// @note If something (e.g. middleware) interrupts the request before this method is called
    /// then the sharded metrics won't be written
    void SetHandlerMetricsShard(std::string_view path, utils::statistics::LabelsSpan labels);

    /// @brief Additional fields for the HTTP access-tskv log.
    /// @note For a WebSocket upgrade, add fields for the HTTP 101 access log entry in HTTP middleware or in
    /// @ref server::handlers::WebsocketHandlerBase::HandleHandshake. The entry is written before
    /// @ref server::handlers::WebsocketHandlerBase::Handle starts.
    [[nodiscard]] logging::AccessTskvLogExtra& GetAccessTskvLogExtra() noexcept USERVER_IMPL_LIFETIME_BOUND;

    /// @overload
    [[nodiscard]] const logging::AccessTskvLogExtra& GetAccessTskvLogExtra() const noexcept USERVER_IMPL_LIFETIME_BOUND;

    /// @cond
    // After request processing, only the access log fields remain available.
    void ResetHandlerData(utils::impl::InternalTag) noexcept;
    /// @endcond

    // TODO : TAXICOMMON-8252
    impl::InternalRequestContext& GetInternalContext() noexcept;

protected:
    RequestContext(RequestContext&&) noexcept;

private:
    utils::AnyStorage<StorageContext>& GetStorageContext() noexcept USERVER_IMPL_LIFETIME_BOUND;
    const utils::AnyStorage<StorageContext>& GetStorageContext() const noexcept USERVER_IMPL_LIFETIME_BOUND;

    struct Impl;
    static constexpr std::size_t kPimplSize = 104;
    utils::FastPimpl<Impl, kPimplSize, alignof(void*)> impl_;
};

template <typename Data>
Data& RequestContext::SetData(const utils::AnyStorageDataTag<StorageContext, Data>& tag, Data data)
    USERVER_IMPL_LIFETIME_BOUND {
    return EmplaceData(tag, std::move(data));
}

template <typename Data, typename... Args>
Data& RequestContext::EmplaceData(const utils::AnyStorageDataTag<StorageContext, Data>& tag, Args&&... args)
    USERVER_IMPL_LIFETIME_BOUND {
    auto& storage = GetStorageContext();
    if (storage.GetOptional(tag)) {
        throw std::runtime_error("Data for the tag is already stored in RequestContext");
    }
    return storage.Emplace(tag, std::forward<Args>(args)...);
}

template <typename Data>
Data& RequestContext::GetData(const utils::AnyStorageDataTag<StorageContext, Data>& tag) USERVER_IMPL_LIFETIME_BOUND {
    return GetStorageContext().Get(tag);
}

template <typename Data>
const Data& RequestContext::GetData(const utils::AnyStorageDataTag<StorageContext, Data>& tag
) const USERVER_IMPL_LIFETIME_BOUND {
    return GetStorageContext().Get(tag);
}

template <typename Data>
Data* RequestContext::GetDataOptional(const utils::AnyStorageDataTag<StorageContext, Data>& tag
) noexcept USERVER_IMPL_LIFETIME_BOUND {
    return GetStorageContext().GetOptional(tag);
}

template <typename Data>
const Data* RequestContext::GetDataOptional(const utils::AnyStorageDataTag<StorageContext, Data>& tag
) const noexcept USERVER_IMPL_LIFETIME_BOUND {
    return GetStorageContext().GetOptional(tag);
}

template <typename Data>
void RequestContext::EraseData(const utils::AnyStorageDataTag<StorageContext, Data>& tag) noexcept {
    GetStorageContext().Erase(tag);
}

}  // namespace server::request

USERVER_NAMESPACE_END
