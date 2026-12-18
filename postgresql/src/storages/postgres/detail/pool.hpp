#pragma once

#include <atomic>
#include <memory>
#include <string_view>
#include <vector>

#include <userver/clients/dns/resolver_fwd.hpp>
#include <userver/concurrent/background_task_storage.hpp>
#include <userver/concurrent/queue.hpp>
#include <userver/dynamic_config/source.hpp>
#include <userver/engine/condition_variable.hpp>
#include <userver/engine/semaphore.hpp>
#include <userver/engine/task/task_processor_fwd.hpp>
#include <userver/engine/task/task_with_result.hpp>
#include <userver/error_injection/settings.hpp>
#include <userver/rcu/rcu.hpp>
#include <userver/testsuite/postgres_control.hpp>
#include <userver/utils/periodic_task.hpp>
#include <userver/utils/token_bucket.hpp>

#include <storages/postgres/congestion_control/limiter.hpp>
#include <storages/postgres/congestion_control/sensor.hpp>
#include <storages/postgres/default_command_controls.hpp>
#include <userver/congestion_control/controllers/linear.hpp>
#include <userver/storages/postgres/detail/connection_ptr.hpp>
#include <userver/storages/postgres/detail/non_transaction.hpp>
#include <userver/storages/postgres/notify.hpp>
#include <userver/storages/postgres/options.hpp>
#include <userver/storages/postgres/statistics.hpp>
#include <userver/storages/postgres/transaction.hpp>

#include <storages/postgres/detail/connection.hpp>
#include <storages/postgres/detail/pg_impl_types.hpp>
#include <storages/postgres/detail/size_guard.hpp>
#include <storages/postgres/detail/statement_stats_storage.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::postgres::detail {

class ConnectionPoolTestHelper;

class ConnectionPool : public std::enable_shared_from_this<ConnectionPool> {
    class EmplaceEnabler;

public:
    ConnectionPool(
        EmplaceEnabler,
        Dsn dsn,
        clients::dns::Resolver* resolver,
        engine::TaskProcessor& bg_task_processor,
        std::string_view db_name,
        const PoolSettings& settings,
        const ConnectionSettings& conn_settings,
        const StatementMetricsSettings& statement_metrics_settings,
        const DefaultCommandControls& default_cmd_ctls,
        const testsuite::PostgresControl& testsuite_pg_ctl,
        error_injection::Settings ei_settings,
        const congestion_control::v2::LinearController::StaticConfig& cc_config,
        dynamic_config::Source config_source,
        USERVER_NAMESPACE::utils::statistics::MetricsStoragePtr metrics,
        std::shared_ptr<DsnAddressHints> address_hints = {}
    );

    ~ConnectionPool();

    static std::shared_ptr<ConnectionPool> Create(
        Dsn dsn,
        clients::dns::Resolver* resolver,
        engine::TaskProcessor& bg_task_processor,
        std::string_view db_name,
        const InitMode& init_mode,
        const PoolSettings& pool_settings,
        const ConnectionSettings& conn_settings,
        const StatementMetricsSettings& statement_metrics_settings,
        const DefaultCommandControls& default_cmd_ctls,
        const testsuite::PostgresControl& testsuite_pg_ctl,
        error_injection::Settings ei_settings,
        const congestion_control::v2::LinearController::StaticConfig& cc_config,
        dynamic_config::Source config_source,
        USERVER_NAMESPACE::utils::statistics::MetricsStoragePtr metrics,
        std::shared_ptr<DsnAddressHints> address_hints = {}
    );

    [[nodiscard]] ConnectionPtr Acquire(engine::Deadline);
    void Release(Connection* connection);

    const InstanceStatistics& GetStatistics() const;
    [[nodiscard]] Transaction Begin(const TransactionOptions& options, OptionalCommandControl trx_cmd_ctl = {});

    [[nodiscard]] NonTransaction Start(OptionalCommandControl cmd_ctl = {});

    NotifyScope Listen(std::string_view channel, OptionalCommandControl cmd_ctl = {});

    CommandControl GetDefaultCommandControl() const;

    void WarmUp(InitMode mode);

    void SetSettings(const PoolSettings& settings);

    void SetConnectionSettings(const ConnectionSettings& settings);

    void SetStatementMetricsSettings(const StatementMetricsSettings& settings);

    const detail::StatementStatsStorage& GetStatementStatsStorage() const { return sts_; }

    void SetMaxConnectionsCc(std::size_t max_connections);

    dynamic_config::Source GetConfigSource() const;

    const Dsn& GetDsn() const;

private:
    friend class ConnectionPoolTestHelper;

    using SizeGuard = postgres::SizeGuard<std::atomic<size_t>>;

    void Init(InitMode mode);

    TimeoutDuration GetExecuteTimeout(OptionalCommandControl) const;

    [[nodiscard]] engine::TaskWithResult<bool> Connect(engine::SemaphoreLock, ConnectionSettings&&);
    bool DoConnect(engine::SemaphoreLock, ConnectionSettings&&);

    void TryCreateConnectionAsync();
    void CheckMinPoolSizeUnderflow();

    void Push(Connection* connection);
    Connection* Pop(engine::Deadline);

    void Clear();

    void CleanupConnection(Connection* connection);
    void DeleteConnection(Connection* connection);
    void DeleteBrokenConnection(Connection* connection);
    void DropExpiredConnection(Connection* connection);
    void DropOutdatedConnection(Connection* connection);

    void AccountConnectionStats(Connection::Statistics stats);

    Connection* AcquireImmediate();
    void MaintainConnections();
    void StartMaintainTask();
    void StopMaintainTask();
    void StopConnectTasks();

    void CheckUserTypes();

    using RecentCounter = USERVER_NAMESPACE::utils::statistics::RecentPeriod<
        USERVER_NAMESPACE::utils::statistics::RelaxedCounter<size_t>,
        size_t>;

    using ConnectionQueue = concurrent::NonFifoMpmcQueue<Connection*>;

    mutable InstanceStatistics stats_;
    Dsn dsn_;
    clients::dns::Resolver* resolver_;
    const std::shared_ptr<DsnAddressHints> address_hints_;
    std::string db_name_;
    rcu::Variable<PoolSettings> settings_;
    rcu::Variable<ConnectionSettings> conn_settings_;
    engine::TaskProcessor& bg_task_processor_;
    USERVER_NAMESPACE::utils::PeriodicTask ping_task_;
    std::shared_ptr<ConnectionQueue> queue_;
    ConnectionQueue::MultiConsumer conn_consumer_;
    ConnectionQueue::MultiProducer conn_producer_;
    engine::Semaphore size_semaphore_;
    engine::Semaphore connecting_semaphore_;
    std::atomic<size_t> wait_count_;
    DefaultCommandControls default_cmd_ctls_;
    testsuite::PostgresControl testsuite_pg_ctl_;
    const error_injection::Settings ei_settings_;
    RecentCounter recent_conn_errors_;
    USERVER_NAMESPACE::utils::TokenBucket cancel_limit_;
    USERVER_NAMESPACE::utils::TokenBucket connecting_rate_limiter_;
    detail::StatementStatsStorage sts_;
    dynamic_config::Source config_source_;
    USERVER_NAMESPACE::utils::statistics::MetricsStoragePtr metrics_;

    // Congestion control stuff
    cc::Sensor cc_sensor_;
    cc::Limiter cc_limiter_;
    congestion_control::v2::LinearController cc_controller_;
    std::atomic<std::size_t> cc_max_connections_{0};

    // The order of destruction of the following BTS fields is important.
    // `close_task_storage_` holds tasks closing underlying PG connections. See @ref
    // PGConnectionWrapper::~PGConnectionWrapper(). Tasks in the other two BTSes may keep connections that will produce
    // close tasks offloaded to this BTS. So, this BTS should outlive the others.
    //
    // `cleanup_task_storage_` holds @ref CleanupConnection() tasks.
    // Tasks in `connect_task_storage_` may produce new connections that have to be released later.
    // And @ref Release() may result in a new task offloaded to `cleanup_task_storage_` BTS.
    // So, this BTS should outlive the last one.
    //
    // `connect_task_storage_` holds the task responsible for opening new connections if open connecions number
    // falls below the minimum.
    // It should be destroyed first to prevent new connections opening and offloading of new tasks to the other BTSes.
    concurrent::BackgroundTaskStorageCore close_task_storage_;
    concurrent::BackgroundTaskStorageCore cleanup_task_storage_;
    concurrent::BackgroundTaskStorageCore connect_task_storage_;
};

}  // namespace storages::postgres::detail

USERVER_NAMESPACE_END
