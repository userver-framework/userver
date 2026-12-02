#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>

#include <mongoc/mongoc.h>
#include <moodycamel/concurrentqueue.h>

#include <storages/mongo/cdriver/async_stream.hpp>
#include <storages/mongo/cdriver/wrappers.hpp>
#include <storages/mongo/pool_impl.hpp>
#include <userver/clients/dns/resolver_fwd.hpp>
#include <userver/concurrent/background_task_storage.hpp>
#include <userver/engine/deadline.hpp>
#include <userver/engine/pulse_event.hpp>
#include <userver/engine/semaphore.hpp>
#include <userver/storages/mongo/pool_config.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/periodic_task.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::mongo::impl::cdriver {

class CDriverPoolImpl final : public PoolImpl {
public:
    struct ClientDeleter final {
        void operator()(mongoc_client_t* client) const noexcept {
            if (client) {
                mongoc_client_destroy(client);
            }
        }
    };

    using ClientPtr = std::unique_ptr<mongoc_client_t, ClientDeleter>;

    class Connection final {
    public:
        Connection(
            ClientPtr client,
            stats::ApmStats* apm_stats,
            std::int64_t epoch,
            engine::SemaphoreLock slot,
            double lifetime_factor
        );

        Connection(Connection&& other) = delete;
        Connection(const Connection&) = delete;
        Connection& operator=(const Connection&) = delete;
        Connection& operator=(const Connection&&) = delete;

        mongoc_client_t* GetNativePtr() { return client_.get(); }

        stats::ConnStats* GetStatsPtr() { return &stats_; }

        std::int64_t GetEpoch() const { return epoch_; }

        bool IsExpired(std::chrono::seconds max_lifetime) const noexcept;

    private:
        // Keep the slot until client_ has finished closing its sockets.
        engine::SemaphoreLock slot_;
        std::int64_t epoch_;
        const std::chrono::steady_clock::time_point created_at_;
        const double lifetime_factor_;
        stats::ConnStats stats_;
        ClientPtr client_{nullptr};
    };

    using ConnPtr = std::unique_ptr<Connection>;

    class BoundClientPtr final {
    public:
        BoundClientPtr(ConnPtr ptr, CDriverPoolImpl* pool) noexcept
            : conn_(ptr.release()), pool_(pool) {
            UASSERT(conn_);
            UASSERT(pool_);
        }

        /// Non-owning view of an owning BoundClientPtr.
        /// Caller must ensure `client` outlives the returned view.
        /// `client` must be owning; borrowing from a borrowed view is not supported.
        static BoundClientPtr Borrowed(const BoundClientPtr& client) noexcept {
            UASSERT(client.conn_);
            UASSERT_MSG(client.pool_, "Borrowed() may only be called on an owning BoundClientPtr");
            return BoundClientPtr{client.conn_};
        }

        BoundClientPtr(BoundClientPtr&& o) noexcept
            : conn_(std::exchange(o.conn_, nullptr)),
              pool_(std::exchange(o.pool_, nullptr)) {}

        BoundClientPtr(const BoundClientPtr&) = delete;
        BoundClientPtr& operator=(const BoundClientPtr&) = delete;
        BoundClientPtr& operator=(BoundClientPtr&&) = delete;

        ~BoundClientPtr() { ReturnIfOwning(); }

        explicit operator bool() const { return conn_ != nullptr; }
        mongoc_client_t* get() { return conn_->GetNativePtr(); }

        stats::EventStats GetEventStatsSnapshot() {
            UASSERT(conn_);
            return conn_->GetStatsPtr()->event_stats;
        }

        void reset() {
            ReturnIfOwning();
            conn_ = nullptr;
            pool_ = nullptr;
        }

    private:
        explicit BoundClientPtr(Connection* borrowed) noexcept : conn_(borrowed) {
            UASSERT(conn_);
        }

        void ReturnIfOwning() noexcept {
            if (conn_ && pool_) {
                pool_->Push(ConnPtr{conn_});
            }
        }

        Connection* conn_ = nullptr;
        CDriverPoolImpl* pool_ = nullptr;  // nullptr => non-owning view
    };

    CDriverPoolImpl(
        utils::ResourceScopeStorage& scopes,
        std::string id,
        const std::string& uri_string,
        const PoolConfig& config,
        clients::dns::Resolver* dns_resolver,
        dynamic_config::Source config_source
    );

    ~CDriverPoolImpl() override;

    const std::optional<std::chrono::seconds>& GetMaxReplicationLag() const;

    void Ping() override;

    size_t InUseApprox() const override;
    size_t SizeApprox() const override;
    size_t MaxSize() const override;
    const stats::ApmStats& GetApmStats() const override;
    void SetMaxSize(size_t max_size) override;

    /// @throws CancelledException, PoolOverloadException
    BoundClientPtr Acquire();

    bool IsBulkWriteSupported() const;

    void RecheckBulkWriteSupport(mongoc_client_t* client);

    void MarkBulkWriteUnsupported();

    void SetPoolSettings(const PoolSettings& pool_settings) override;

    // Cannot be called in parallel
    void SetConnectionString(const std::string& connection_string) override;

private:
    ConnPtr Pop();
    void Push(ConnPtr) noexcept;

    void Drop(ConnPtr) noexcept;

    ConnPtr TryGetIdle();

    ConnPtr Create(engine::SemaphoreLock slot);

    void DoMaintenance();

    const std::string app_name_;

    std::string orig_connection_string_;
    std::atomic<std::int64_t> epoch_{0};
    rcu::Variable<UriPtr> uri_;

    AsyncStreamInitiatorData init_data_;

    std::atomic<size_t> max_size_;
    std::atomic<size_t> idle_limit_;
    std::atomic<std::chrono::seconds> max_connection_lifetime_;
    const std::chrono::milliseconds queue_timeout_;
    std::atomic<size_t> size_;
    enum class BulkWriteSupport { kUnknown, kSupported, kUnsupported };
    std::atomic<BulkWriteSupport> bulk_write_support_{BulkWriteSupport::kUnknown};
    engine::Semaphore in_use_semaphore_;
    engine::Semaphore connecting_semaphore_;
    engine::Semaphore live_connections_semaphore_;
    engine::PulseEvent connection_available_;
    const PoolConfig pool_config_;
    stats::ApmStats apm_stats_;
    // queue_ must be after the apm_stats_, so apm_stats_ is used in connections
    moodycamel::ConcurrentQueue<ConnPtr> queue_;
    concurrent::BackgroundTaskStorage close_tasks_;
    utils::PeriodicTask maintenance_task_;
};

}  // namespace storages::mongo::impl::cdriver

USERVER_NAMESPACE_END
