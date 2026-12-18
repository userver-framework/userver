#include <storages/postgres/detail/pool.hpp>

#include <chrono>

#include <storages/postgres/deadline.hpp>
#include <storages/postgres/detail/statement_stats_storage.hpp>

#include <userver/dynamic_config/value.hpp>
#include <userver/engine/async.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/engine/task/cancel.hpp>
#include <userver/logging/log.hpp>
#include <userver/storages/postgres/detail/time_types.hpp>
#include <userver/storages/postgres/exceptions.hpp>
#include <userver/testsuite/testpoint.hpp>
#include <userver/utils/algo.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/async.hpp>
#include <userver/utils/impl/userver_experiments.hpp>

#include <dynamic_config/variables/POSTGRES_CONGESTION_CONTROL_SETTINGS.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::postgres::detail {

namespace {

constexpr std::chrono::seconds kRecentErrorPeriod{15};

// Part of max_pool that can be cancelled at once
constexpr std::size_t kCancelRatio = 2;
constexpr std::chrono::seconds kCancelPeriod{1};

constexpr std::chrono::seconds kMaintainInterval{30};
constexpr std::chrono::seconds kMaxIdleDuration{15};
constexpr const char* kMaintainTaskName = "pg_maintain";

constexpr std::chrono::seconds kConnectingTimeout{2};
constexpr auto kPendingConnectsMax{1};

// Max idle connections that can be dropped in one run of maintenance task
constexpr auto kIdleDropLimit = 1;

// Practically unlimited number on concurrent establishing connections
constexpr auto kUnlimitedConnecting = std::numeric_limits<std::size_t>::max();

class Stopwatch {
public:
    using Accumulator =
        USERVER_NAMESPACE::utils::statistics::RecentPeriod<Percentile, Percentile, detail::SteadyCoarseClock>;
    explicit Stopwatch(Accumulator& acc)
        : accum_{acc},
          start_{SteadyClock::now()}
    {}
    ~Stopwatch() {
        accum_.GetCurrentCounter()
            .Account(std::chrono::duration_cast<std::chrono::milliseconds>(SteadyClock::now() - start_).count());
    }

private:
    Accumulator& accum_;
    SteadyClock::time_point start_;
};

auto MakeLogExtraFromConnectionStats(const InstanceStatistics& stats) {
    return logging::LogExtra{
        {{"pg_conn_active", stats.connection.active},
         {"pg_conn_open", stats.connection.open_total.Load().value},
         {"pg_conn_max", stats.connection.maximum}}
    };
}

USERVER_NAMESPACE::utils::TokenBucket::RefillPolicy MakeConnectingRateLimiterRefillPolicy(
    const std::size_t connecting_interval_ms
) {
    return USERVER_NAMESPACE::utils::TokenBucket::RefillPolicy{
        1,
        connecting_interval_ms > 0
            ? std::chrono::milliseconds{connecting_interval_ms}
            : USERVER_NAMESPACE::utils::TokenBucket::Duration::zero()
    };
}

}  // namespace

class ConnectionPool::EmplaceEnabler {};

ConnectionPool::ConnectionPool(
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
    std::shared_ptr<DsnAddressHints> address_hints
)
    : dsn_{std::move(dsn)},
      resolver_{resolver},
      address_hints_{std::move(address_hints)},
      db_name_{db_name},
      settings_{settings},
      conn_settings_{conn_settings},
      bg_task_processor_{bg_task_processor},
      queue_{ConnectionQueue::Create()},
      conn_consumer_{queue_->GetMultiConsumer()},
      conn_producer_{queue_->GetMultiProducer()},
      size_semaphore_{settings.max_size},
      connecting_semaphore_{settings.connecting_limit ? settings.connecting_limit : kUnlimitedConnecting},
      wait_count_{0},
      default_cmd_ctls_(default_cmd_ctls),
      testsuite_pg_ctl_{testsuite_pg_ctl},
      ei_settings_(std::move(ei_settings)),
      cancel_limit_{std::max(std::size_t{1}, settings.max_size / kCancelRatio), {1, kCancelPeriod}},
      connecting_rate_limiter_{1, MakeConnectingRateLimiterRefillPolicy(settings.connecting_interval_ms)},
      sts_{statement_metrics_settings},
      config_source_(config_source),
      metrics_(std::move(metrics)),
      cc_sensor_(*this),
      cc_limiter_(*this),
      cc_controller_(
          USERVER_NAMESPACE::utils::StrCat("postgres", db_name),
          cc_sensor_,
          cc_limiter_,
          stats_.congestion_control,
          cc_config,
          config_source,
          [](const dynamic_config::Snapshot& config) {
              const auto& cfg = config[::dynamic_config::POSTGRES_CONGESTION_CONTROL_SETTINGS];
              return congestion_control::v2::ConvertConfig(cfg);
          }
      )
{
    if (USERVER_NAMESPACE::utils::impl::kPgCcExperiment.IsEnabled()) {
        cc_controller_.Start();
    }
}

ConnectionPool::~ConnectionPool() {
    StopMaintainTask();
    StopConnectTasks();
    Clear();
}

std::shared_ptr<ConnectionPool> ConnectionPool::Create(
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
    std::shared_ptr<DsnAddressHints> address_hints
) {
    // FP?: pointer magic in boost.lockfree
    // NOLINTNEXTLINE(clang-analyzer-cplusplus.NewDeleteLeaks)
    auto impl = std::make_shared<ConnectionPool>(
        EmplaceEnabler{},
        std::move(dsn),
        resolver,
        bg_task_processor,
        db_name,
        pool_settings,
        conn_settings,
        statement_metrics_settings,
        default_cmd_ctls,
        testsuite_pg_ctl,
        std::move(ei_settings),
        cc_config,
        config_source,
        std::move(metrics),
        std::move(address_hints)
    );
    // Init() uses shared_from_this for connections and cannot be called from
    // ctor
    impl->Init(init_mode);
    return impl;
}

void ConnectionPool::Init(InitMode mode) {
    if (dsn_.GetUnderlying().empty()) {
        throw InvalidConfig("PostgreSQL Dsn is empty");
    }

    auto settings = settings_.Read();

    if (settings->min_size > settings->max_size) {
        throw InvalidConfig("PostgreSQL pool max size is less than requested initial size");
    }

    WarmUp(mode);

    if (conn_settings_.ReadCopy().user_types == ConnectionSettings::kUserTypesEnforced) {
        CheckUserTypes();
    }

    StartMaintainTask();
}

void ConnectionPool::WarmUp(InitMode mode) {
    const auto settings = settings_.Read();
    const auto current_size = size_semaphore_.UsedApprox();
    if (current_size >= settings->min_size) {
        return;
    }

    const auto connections_to_create = settings->min_size - current_size;
    LOG_INFO()
        << (mode == InitMode::kAsync ? "Asynchronously" : "Synchronously")
        << " warming up PostgreSQL connection pool, creating up to " << connections_to_create << " connections to "
        << DsnCutPassword(dsn_) << " to reach min_size " << settings->min_size;

    std::vector<engine::TaskWithResult<bool>> tasks;
    tasks.reserve(connections_to_create);
    const auto conn_settings = conn_settings_.ReadCopy();
    for (std::size_t i = 0; i < connections_to_create; ++i) {
        tasks.push_back(
            Connect(engine::SemaphoreLock{size_semaphore_, std::try_to_lock}, ConnectionSettings{conn_settings})
        );
    }

    if (mode == InitMode::kAsync) {
        for (auto& task : tasks) {
            connect_task_storage_.Detach(std::move(task));
        }
        LOG_INFO() << "Pool warm-up is ongoing";
        return;
    }

    for (auto& t : tasks) {
        try {
            const auto success = t.Get();
            if (!success) {
                LOG_ERROR() << "Failed to establish connection to PostgreSQL server";
            }
        } catch (const std::exception& e) {
            LOG_ERROR()
                << "Failed to establish connection with PostgreSQL server " << DsnCutPassword(dsn_) << ": " << e;
        }
    }

    const auto connections_count = size_semaphore_.UsedApprox();
    if (connections_count < settings->min_size) {
        LOG_WARNING()
            << "Pool warm-up is incomplete, " << settings->min_size - connections_count
            << " connections have not been opened, " << connections_count << " connections are ready to use";
    } else {
        LOG_INFO() << "Pool warm-up completed, " << connections_count << " connections are ready to use";
    }
}

ConnectionPtr ConnectionPool::Acquire(engine::Deadline deadline) {
    // Obtain smart pointer first to prolong lifetime of this object
    auto shared_this = shared_from_this();

    CheckDeadlineIsExpired();
    ConnectionPtr connection{Pop(deadline), std::move(shared_this)};
    ++stats_.connection.used;
    CheckDeadlineIsExpired();

    return connection;
}

void ConnectionPool::AccountConnectionStats(Connection::Statistics conn_stats) {
    auto now = SteadyClock::now();

    stats_.connection.prepared_statements.GetCurrentCounter().Account(conn_stats.prepared_statements_current);

    stats_.transaction.total += Rate{conn_stats.trx_total};
    stats_.transaction.commit_total += Rate{conn_stats.commit_total};
    stats_.transaction.rollback_total += Rate{conn_stats.rollback_total};
    stats_.transaction.out_of_trx_total += Rate{conn_stats.out_of_trx};
    stats_.transaction.parse_total += Rate{conn_stats.parse_total};
    stats_.transaction.execute_total += Rate{conn_stats.execute_total};
    stats_.transaction.reply_total += Rate{conn_stats.reply_total};
    stats_.transaction.portal_bind_total += Rate{conn_stats.portal_bind_total};
    stats_.transaction.error_execute_total += Rate{conn_stats.error_execute_total};
    stats_.transaction.execute_timeout += Rate{conn_stats.execute_timeout};
    stats_.transaction.duplicate_prepared_statements += Rate{conn_stats.duplicate_prepared_statements};

    stats_.transaction.total_percentile.GetCurrentCounter()
        .Account(std::chrono::duration_cast<
                     std::chrono::milliseconds>(conn_stats.trx_end_time - conn_stats.trx_start_time)
                     .count());
    stats_.transaction.busy_percentile.GetCurrentCounter()
        .Account(std::chrono::duration_cast<std::chrono::milliseconds>(conn_stats.sum_query_duration).count());
    stats_.transaction.wait_start_percentile.GetCurrentCounter()
        .Account(std::chrono::duration_cast<
                     std::chrono::milliseconds>(conn_stats.work_start_time - conn_stats.trx_start_time)
                     .count());
    stats_.transaction.wait_end_percentile.GetCurrentCounter()
        .Account(std::chrono::duration_cast<
                     std::chrono::milliseconds>(conn_stats.trx_end_time - conn_stats.last_execute_finish)
                     .count());
    stats_.transaction.return_to_pool_percentile.GetCurrentCounter()
        .Account(std::chrono::duration_cast<std::chrono::milliseconds>(now - conn_stats.trx_end_time).count());
}

void ConnectionPool::Release(Connection* connection) {
    UASSERT(connection);
    using DecGuard = storages::postgres::SizeGuard<USERVER_NAMESPACE::utils::statistics::RelaxedCounter<uint32_t>>;
    DecGuard dg{stats_.connection.used, DecGuard::DontIncrement{}};

    std::optional<Connection::Statistics> connection_stats{};
    // Grab stats only if connection is not in transaction
    if (!connection->IsInTransaction()) {
        connection_stats.emplace(connection->GetStatsAndReset());
    }

    if (!connection->IsConnected() || connection->IsBroken()) {
        DeleteBrokenConnection(connection);
    } else if (connection->IsIdle()) {
        Push(connection);
    } else {
        // Connection cleanup is done asynchronously while returning control to
        // the user
        cleanup_task_storage_.Detach(USERVER_NAMESPACE::utils::CriticalAsyncBackground(
            "cancel_and_clear_conn",
            bg_task_processor_,
            [this, connection, dec_cnt = std::move(dg)] {
                LOG_LIMITED_WARNING() << "Released connection in busy state. Trying to clean up...";
                TESTPOINT("pg_cleanup", formats::json::Value{});
                CleanupConnection(connection);
            }
        ));
    }

    // We want to account the stats AFTER the connection is returned to the pool,
    // because the procedure is somewhat heavy and there's no point to prevent the
    // connection from being reused
    if (connection_stats.has_value()) {
        AccountConnectionStats(std::move(*connection_stats));
    }
}

const InstanceStatistics& ConnectionPool::GetStatistics() const {
    auto settings = settings_.Read();
    stats_.connection.active = size_semaphore_.UsedApprox();
    stats_.connection.waiting = wait_count_.load(std::memory_order_relaxed);
    stats_.connection.maximum = settings->max_size;
    stats_.connection.max_queue_size = settings->max_queue_size;
    return stats_;
}

Transaction ConnectionPool::Begin(const TransactionOptions& options, OptionalCommandControl trx_cmd_ctl) {
    const auto trx_start_time = detail::SteadyClock::now();
    const auto deadline = testsuite_pg_ctl_.MakeExecuteDeadline(GetExecuteTimeout(trx_cmd_ctl));
    auto conn = Acquire(deadline);
    UASSERT(conn);
    return Transaction{std::move(conn), options, trx_cmd_ctl, trx_start_time};
}

NonTransaction ConnectionPool::Start(OptionalCommandControl cmd_ctl) {
    const auto start_time = detail::SteadyClock::now();
    const auto deadline = testsuite_pg_ctl_.MakeExecuteDeadline(GetExecuteTimeout(cmd_ctl));
    auto conn = Acquire(deadline);
    UASSERT(conn);
    return NonTransaction{std::move(conn), start_time};
}

NotifyScope ConnectionPool::Listen(std::string_view channel, OptionalCommandControl cmd_ctl) {
    const auto deadline = testsuite_pg_ctl_.MakeExecuteDeadline(GetExecuteTimeout(cmd_ctl));
    auto conn = Acquire(deadline);
    UASSERT(conn);
    return NotifyScope{std::move(conn), channel, cmd_ctl};
}

TimeoutDuration ConnectionPool::GetExecuteTimeout(OptionalCommandControl cmd_ctl) const {
    if (cmd_ctl) {
        return cmd_ctl->network_timeout_ms;
    }

    return GetDefaultCommandControl().network_timeout_ms;
}

CommandControl ConnectionPool::GetDefaultCommandControl() const { return default_cmd_ctls_.GetDefaultCmdCtl(); }

void ConnectionPool::SetSettings(const PoolSettings& settings) {
    auto max_connections = settings.max_size;
    auto cc_max_connections = cc_max_connections_.load();
    if (cc_max_connections_ > 0 && cc_max_connections < max_connections) {
        max_connections = cc_max_connections;
    }

    const auto old_settings = settings_.ReadCopy();
    if (old_settings == settings) {
        return;
    }
    if (old_settings.max_size != max_connections) {
        size_semaphore_.SetCapacity(max_connections);
        cancel_limit_.SetMaxSize(std::max(std::size_t{1}, max_connections / kCancelRatio));
    }
    if (old_settings.connecting_limit != settings.connecting_limit) {
        connecting_semaphore_.SetCapacity(settings.connecting_limit ? settings.connecting_limit : kUnlimitedConnecting);
    }
    if (old_settings.connecting_interval_ms != settings.connecting_interval_ms) {
        connecting_rate_limiter_.SetRefillPolicy(MakeConnectingRateLimiterRefillPolicy(settings.connecting_interval_ms)
        );
    }

    auto writer = settings_.StartWrite();
    *writer = settings;
    writer->max_size = max_connections;
    writer.Commit();

    if (old_settings.min_size < settings.min_size) {
        WarmUp(InitMode::kAsync);
    }
}

void ConnectionPool::SetConnectionSettings(const ConnectionSettings& settings) {
    auto writer = conn_settings_.StartWrite();
    if (*writer != settings) {
        const auto old_settings = *writer;
        const auto old_version = old_settings.version;
        *writer = settings;
        writer->statement_log_mode = old_settings.statement_log_mode;
        if (old_settings.RequiresConnectionReset(settings)) {
            writer->version = old_version + 1;
        }
        writer.Commit();
    }
}

void ConnectionPool::SetStatementMetricsSettings(const StatementMetricsSettings& settings) {
    sts_.SetSettings(settings);
}

void ConnectionPool::SetMaxConnectionsCc(std::size_t max_connections) { cc_max_connections_ = max_connections; }

dynamic_config::Source ConnectionPool::GetConfigSource() const { return config_source_; }

const Dsn& ConnectionPool::GetDsn() const { return dsn_; }

engine::TaskWithResult<bool> ConnectionPool::Connect(engine::SemaphoreLock lock, ConnectionSettings&& conn_settings) {
    return engine::AsyncNoTracing(
        [this, size_lock = std::move(lock), conn_settings = std::move(conn_settings)]() mutable {
            if (!size_lock) {
                size_lock = engine::SemaphoreLock{size_semaphore_, kConnectingTimeout};
            }
            return DoConnect(std::move(size_lock), std::move(conn_settings));
        }
    );
}

bool ConnectionPool::DoConnect(engine::SemaphoreLock size_lock, ConnectionSettings&& conn_settings) {
    if (!size_lock) {
        return false;
    }
    LOG_TRACE() << "Creating PostgreSQL connection, current pool size: " << size_semaphore_.UsedApprox();
    const engine::SemaphoreLock connecting_lock{connecting_semaphore_, kConnectingTimeout};
    if (!connecting_lock) {
        LOG_WARNING() << "Pool has too many establishing connections";
        return false;
    }
    const uint32_t conn_id = static_cast<uint32_t>((++stats_.connection.open_total).value);
    std::unique_ptr<Connection> connection;
    const Stopwatch st{stats_.connection_percentile};
    try {
        connection = Connection::Connect(
            dsn_,
            resolver_,
            bg_task_processor_,
            close_task_storage_,
            conn_id,
            std::move(conn_settings),
            default_cmd_ctls_,
            testsuite_pg_ctl_,
            ei_settings_,
            std::move(size_lock),
            metrics_,
            address_hints_.get()
        );
    } catch (const ConnectionTimeoutError&) {
        // No problem if it's connection error
        ++stats_.connection.error_timeout;
        ++stats_.connection.error_total;
        ++stats_.connection.drop_total;
        ++recent_conn_errors_.GetCurrentCounter();
        return false;
    } catch (const ConnectionError&) {
        // No problem if it's connection error
        ++stats_.connection.error_total;
        ++stats_.connection.drop_total;
        ++recent_conn_errors_.GetCurrentCounter();
        return false;
    } catch (const Error& ex) {
        ++stats_.connection.error_total;
        ++stats_.connection.drop_total;
        LOG_WARNING() << "Connection creation failed with error: " << ex;
        throw;
    }
    LOG_TRACE() << "PostgreSQL connection created";

    // Clean up the statistics and not account it
    [[maybe_unused]] const auto& stats = connection->GetStatsAndReset();

    Push(connection.release());
    return true;
}

void ConnectionPool::TryCreateConnectionAsync() {
    auto conn_settings = conn_settings_.ReadCopy();
    // Checking errors is more expensive than incrementing an atomic, so we
    // check it only if we can start a new connection.
    const auto recent_errors = recent_conn_errors_.GetStatsForPeriod(kRecentErrorPeriod, true);
    if (recent_errors < conn_settings.recent_errors_threshold) {
        if (recent_errors > 0 && !connecting_rate_limiter_.Obtain()) {
            ++stats_.connection.rate_limit_throttled;
            LOG_LIMITED_WARNING()
                << "Connection rate limit exceeded, skipping new connection attempt"
                << " (recent_errors = " << recent_errors << ")";
            return;
        }
        engine::SemaphoreLock size_lock{size_semaphore_, std::try_to_lock};
        if (size_lock || connect_task_storage_.ActiveTasksApprox() <= kPendingConnectsMax) {
            connect_task_storage_.Detach(Connect(std::move(size_lock), std::move(conn_settings)));
        }
    } else {
        LOG_LIMITED_WARNING(
            "Too many connection errors in recent period: {} >= {}",
            recent_errors,
            conn_settings.recent_errors_threshold
        );
    }
}

void ConnectionPool::CheckMinPoolSizeUnderflow() {
    auto settings = settings_.Read();
    auto count = size_semaphore_.UsedApprox();
    if (count < settings->min_size) {
        LOG_DEBUG()
            << "Current pool size is less than min_size (" << count << " < " << settings->min_size
            << "). Replenish missing connections.";
        // A settings change or a short TTL can retire the whole idle pool in one
        // maintenance pass. Refill the deficit instead of adding only one
        // connection per maintenance interval. Keep attempts bounded on errors.
        const auto connections_to_create = settings->min_size - count;
        for (std::size_t i = 0; i < connections_to_create; ++i) {
            TryCreateConnectionAsync();
        }
    }
}

void ConnectionPool::Push(Connection* connection) {
    // However unlikely, this could happen when we return connection after
    // asynchronous cleanup routine.
    // A good safety measure anyway.
    if (connection->IsBroken() || connection->IsInAbortedPipeline()) {
        DeleteBrokenConnection(connection);
        return;
    }

    auto conn_settings = conn_settings_.Read();
    if (connection->GetSettings().version < conn_settings->version) {
        DropOutdatedConnection(connection);
        return;
    }

    if (connection->IsExpired()) {
        DropExpiredConnection(connection);
        return;
    }

    if (!conn_producer_.PushNoblock(std::move(connection))) {
        // TODO Reflect this as a statistics error
        LOG_WARNING() << "Couldn't push connection back to the pool. Deleting...";
        DeleteConnection(connection);
    }
}

Connection* ConnectionPool::Pop(engine::Deadline deadline) {
    if (engine::current_task::ShouldCancel()) {
        throw PoolError("Task was cancelled before trying to get a connection");
    }

    if (deadline.IsReached()) {
        ++stats_.connection.error_timeout;
        throw PoolError("Deadline reached before trying to get a connection");
    }
    const Stopwatch st{stats_.acquire_percentile};
    Connection* connection = nullptr;
    auto conn_settings = conn_settings_.Read();
    while (conn_consumer_.PopNoblock(connection)) {
        if (connection->GetSettings().version < conn_settings->version) {
            DropOutdatedConnection(connection);
            continue;
        }
        if (connection->IsExpired()) {
            DropExpiredConnection(connection);
            continue;
        }
        return connection;
    }

    auto settings = settings_.Read();
    const SizeGuard wg(wait_count_);
    if (wg.GetValue() > settings->max_queue_size) {
        ++stats_.queue_size_errors;
        throw PoolError("Wait queue size exceeded");
    }
    // No connections found - create a new one if pool is not exhausted
    LOG_DEBUG() << "No idle connections, waiting for one for " << deadline.TimeLeft();

    TryCreateConnectionAsync();

    if (conn_consumer_.Pop(connection, deadline)) {
        return connection;
    }

    if (engine::current_task::ShouldCancel()) {
        throw PoolError("Task was cancelled while waiting for connection");
    }

    ++stats_.pool_exhaust_errors;
    throw PoolError(
        fmt::format(
            "No available connections found. Connecting: {}. Max concurrent "
            "connecting: {}. Active: {}. Max active {}",
            connecting_semaphore_.UsedApprox(),
            connecting_semaphore_.GetCapacity(),
            size_semaphore_.UsedApprox(),
            size_semaphore_.GetCapacity()
        ),
        db_name_
    );
}

void ConnectionPool::Clear() {
    // A CleanupConnection() task may still call Push().
    // So, we clean up the queue after the task storage.
    cleanup_task_storage_.CancelAndWait();

    queue_.reset();
    std::move(conn_producer_).Reset();

    Connection* connection = nullptr;
    while (conn_consumer_.PopNoblock(connection)) {
        DeleteConnection(connection);
    }

    std::move(conn_consumer_).Reset();

    close_task_storage_.CancelAndWait();
}

void ConnectionPool::CleanupConnection(Connection* connection) {
    try {
        if (cancel_limit_.Obtain()) {
            connection->CancelAndCleanup(kCleanupTimeout);
            if (connection->IsIdle()) {
                LOG_DEBUG() << "Successfully cleaned up a dirty connection";
                AccountConnectionStats(connection->GetStatsAndReset());
                Push(connection);
                return;
            }
        } else {
            // Too many connections are cancelling ATM, we cannot afford running
            // many synchronous calls and/or keep precious connections hanging.
            // Assume a router with sane connection management logic is in place.
            if (connection->Cleanup(kCleanupTimeout)) {
                LOG_DEBUG()
                    << "Successfully finished waiting for a dirty connection "
                       "to clean up itself";
                AccountConnectionStats(connection->GetStatsAndReset());
                Push(connection);
                return;
            }
            if (!connection->IsConnected()) {
                DeleteBrokenConnection(connection);
                return;
            }
        }
    } catch (const std::exception& e) {
        LOG_WARNING() << "Exception while cleaning up a dirty connection: " << e;
    }
    LOG_WARNING() << "Failed to cleanup a dirty connection, deleting..." << MakeLogExtraFromConnectionStats(stats_);
    ++stats_.connection.error_total;
    ++recent_conn_errors_.GetCurrentCounter();
    DeleteConnection(connection);
}

void ConnectionPool::DeleteConnection(Connection* connection) {
    delete connection;
    ++stats_.connection.drop_total;
}

void ConnectionPool::DeleteBrokenConnection(Connection* connection) {
    ++stats_.connection.error_total;
    ++recent_conn_errors_.GetCurrentCounter();
    TESTPOINT("pg_recent_conn_error", formats::json::Value{});
    LOG_WARNING() << "Released connection in closed state. Deleting..." << MakeLogExtraFromConnectionStats(stats_);
    DeleteConnection(connection);
}

void ConnectionPool::DropExpiredConnection(Connection* connection) {
    LOG_INFO() << "Dropping expired connection" << MakeLogExtraFromConnectionStats(stats_);
    DeleteConnection(connection);
}

void ConnectionPool::DropOutdatedConnection(Connection* connection) {
    LOG_INFO() << "Dropping connection with outdated settings" << MakeLogExtraFromConnectionStats(stats_);
    DeleteConnection(connection);
}

Connection* ConnectionPool::AcquireImmediate() {
    Connection* conn = nullptr;
    auto conn_settings = conn_settings_.Read();
    while (conn_consumer_.PopNoblock(conn)) {
        if (conn->GetSettings().version < conn_settings->version) {
            // Release the pool slot before maintenance computes the deficit.
            conn->Close();
            DropOutdatedConnection(conn);
            continue;
        }
        if (conn->IsExpired()) {
            conn->Close();
            DropExpiredConnection(conn);
            continue;
        }
        ++stats_.connection.used;
        return conn;
    }
    ++stats_.pool_exhaust_errors;
    return nullptr;
}

void ConnectionPool::MaintainConnections() {
    // No point in doing database roundtrips if there are queries waiting for
    // connections
    if (wait_count_ > 0) {
        LOG_DEBUG() << "No ping required for connection pool " << DsnCutPassword(dsn_);
        return;
    }

    LOG_DEBUG() << "Ping connection pool " << DsnCutPassword(dsn_);
    auto stale_connection = true;
    auto count = size_semaphore_.UsedApprox();
    auto idle_drop_left = kIdleDropLimit;
    auto settings = settings_.Read();

    // A max_size reduction bypasses the regular idle-drop limit to shrink the pool promptly
    auto force_drop_left = count > settings->max_size ? count - settings->max_size : 0;
    while (count > 0 && (force_drop_left > 0 || stale_connection)) {
        try {
            auto deleter = [this](Connection* c) { DeleteConnection(c); };
            std::unique_ptr<Connection, decltype(deleter)> conn(AcquireImmediate(), deleter);
            if (!conn) {
                LOG_DEBUG() << "All connections to `" << DsnCutPassword(dsn_) << "` are busy";
                break;
            }
            stale_connection = conn->GetIdleDuration() >= kMaxIdleDuration;
            if (count > settings->min_size && (force_drop_left > 0 || idle_drop_left > 0)) {
                if (force_drop_left > 0) {
                    --force_drop_left;
                } else {
                    --idle_drop_left;
                }
                --stats_.connection.used;
                LOG_DEBUG() << "Drop idle connection to `" << DsnCutPassword(dsn_) << '`';
                // Close synchronously
                conn->Close();
            } else {
                // Cannot use ConnectionPtr here as we must not use
                // shared_from_this() here (this would prolong pool's lifetime and
                // can cause a deadlock on the periodic task). But we can be sure
                // that `this` outlives the task.
                const auto releaser = [this](Connection* c) { Release(c); };
                std::unique_ptr<Connection, decltype(releaser)> capture(conn.release(), releaser);
                capture->Ping();
            }
        } catch (const RuntimeError& e) {
            LOG_LIMITED_WARNING() << "Exception while pinging connection to `" << DsnCutPassword(dsn_) << "`: " << e;
        }
        --count;
    }

    // Check and maintain minimum count of connections
    CheckMinPoolSizeUnderflow();
}

void ConnectionPool::StartMaintainTask() {
    using Flags = USERVER_NAMESPACE::utils::PeriodicTask::Flags;

    ping_task_.Start(kMaintainTaskName, {kMaintainInterval, Flags::kStrong}, [this] { MaintainConnections(); });
}

void ConnectionPool::StopMaintainTask() { ping_task_.Stop(); }

void ConnectionPool::StopConnectTasks() {
    const auto task_count = connect_task_storage_.ActiveTasksApprox();
    if (task_count) {
        LOG_INFO() << "Waiting for " << task_count << " background tasks to complete";
    }
    connect_task_storage_.CancelAndWait();
}

void ConnectionPool::CheckUserTypes() {
    try {
        auto conn = Acquire(engine::Deadline::FromDuration(kConnectingTimeout));
        conn->GetUserTypes().CheckRegisteredTypes();
    } catch (const PoolError& err) {
        LOG_WARNING() << "Failed to check registered user types: " << err;
    }
}

}  // namespace storages::postgres::detail

USERVER_NAMESPACE_END
