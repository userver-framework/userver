#include <storages/postgres/tests/util_pgtest.hpp>

#include <chrono>
#include <cstddef>
#include <vector>

#include <userver/utest/utest.hpp>

#include <userver/engine/async.hpp>
#include <userver/engine/deadline.hpp>
#include <userver/engine/mutex.hpp>
#include <userver/engine/sleep.hpp>

#include <storages/postgres/detail/connection.hpp>
#include <storages/postgres/detail/pool.hpp>
#include <storages/postgres/postgres_config.hpp>
#include <userver/dynamic_config/test_helpers.hpp>
#include <userver/server/request/task_inherited_data.hpp>
#include <userver/storages/postgres/dsn.hpp>
#include <userver/storages/postgres/exceptions.hpp>
#include <userver/storages/postgres/query_queue.hpp>
#include <userver/utils/statistics/metrics_storage.hpp>

USERVER_NAMESPACE_BEGIN

namespace pg = storages::postgres;

namespace storages::postgres::detail {

class ConnectionPoolTestHelper final {
public:
    static void MaintainConnections(ConnectionPool& pool) { pool.MaintainConnections(); }

    static void StopMaintainTask(ConnectionPool& pool) { pool.StopMaintainTask(); }

    static std::size_t GetCancelLimit(ConnectionPool& pool) { return pool.cancel_limit_.GetMaxSizeApprox(); }
};

}  // namespace storages::postgres::detail

namespace {

void PoolTransaction(const std::shared_ptr<pg::detail::ConnectionPool>& pool) {
    pg::Transaction trx{pg::detail::ConnectionPtr(nullptr)};
    pg::ResultSet res{nullptr};

    // TODO Check idle connection count before and after begin
    UEXPECT_NO_THROW(trx = pool->Begin(pg::TransactionOptions{}));
    UEXPECT_NO_THROW(res = trx.Execute("select 1"));
    EXPECT_FALSE(res.IsEmpty()) << "Result set is obtained";
    // TODO Check idle connection count before and after commit
    UEXPECT_NO_THROW(trx.Commit());
    UEXPECT_THROW(trx.Commit(), pg::NotInTransaction);
    UEXPECT_NO_THROW(trx.Rollback());
}

std::shared_ptr<pg::detail::ConnectionPool> CreateCleanupPool(
    const pg::Dsn& dsn,
    engine::TaskProcessor& task_processor,
    pg::InitMode init_mode,
    pg::CommandControl command_control,
    pg::PoolSettings pool_settings = pg::PoolSettings{1, 1, 10}
) {
    return pg::detail::ConnectionPool::Create(
        dsn,
        nullptr,
        task_processor,
        "",
        init_mode,
        pool_settings,
        kCachePreparedStatements,
        {},
        storages::postgres::DefaultCommandControls(command_control, {}, {}),
        testsuite::PostgresControl{},
        error_injection::Settings{},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );
}

void WaitCleanupFinished(const std::shared_ptr<pg::detail::ConnectionPool>& pool) {
    constexpr auto kWaitTimeout = std::chrono::seconds{5};
    constexpr auto kStep = std::chrono::milliseconds{20};

    const auto deadline = engine::Deadline::FromDuration(kWaitTimeout);
    while (!deadline.IsReached()) {
        // Wait for the connection to be returned to the pool
        if (pool->GetStatistics().connection.used == 0) {
            return;
        }
        engine::SleepFor(kStep);
    }

    FAIL() << "Timed out waiting for cleanup task completion";
}

void WaitForPoolSize(const std::shared_ptr<pg::detail::ConnectionPool>& pool, std::size_t expected_size) {
    constexpr auto kWaitTimeout = std::chrono::seconds{5};
    constexpr auto kStep = std::chrono::milliseconds{20};

    const auto deadline = engine::Deadline::FromDuration(kWaitTimeout);
    while (!deadline.IsReached()) {
        if (pool->GetStatistics().connection.open_total.Load().value >= expected_size) {
            return;
        }
        engine::SleepFor(kStep);
    }

    FAIL() << "Timed out waiting for pool size " << expected_size;
}

void WaitForFailedConnectionAttempts(const pg::detail::ConnectionPool& pool, std::size_t expected_attempts) {
    constexpr auto kStep = std::chrono::milliseconds{20};
    const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
    while (!deadline.IsReached()) {
        const auto& stats = pool.GetStatistics().connection;
        if (stats.active == 0 && stats.error_total.Load() >= expected_attempts) {
            return;
        }
        engine::SleepFor(kStep);
    }
}

pg::Rate TriggerCleanupWithExpiredInheritedDeadline(const std::shared_ptr<pg::detail::ConnectionPool>& pool) {
    // Start a transaction and leave it in an "invalid" state
    {
        pg::Transaction trx{pg::detail::ConnectionPtr(nullptr)};
        UEXPECT_NO_THROW(trx = pool->Begin({})) << "Start transaction in a pool";
        UEXPECT_THROW(trx.Execute("select pg_sleep(1)"), pg::QueryCancelled) << "Fail statement on timeout";

        // Set the deadline for the current task.
        // It is important to do this right before commit (returning the connection to the pool),
        // to verify the deadline's effect specifically on the cleanup process
        server::request::TaskInheritedData inherited_data{};
        inherited_data.deadline = engine::Deadline::Passed();
        server::request::kTaskInheritedData.Set(std::move(inherited_data));
        EXPECT_ANY_THROW(trx.Commit()) << "Connection is left in an unusable state";
    }

    // Wait for the connection to be returned to the pool
    WaitCleanupFinished(pool);

    // Reset the task deadline just in case
    server::request::kTaskInheritedData.Erase();
    return pool->GetStatistics().connection.error_total.Load();
}

}  // namespace

namespace storages::postgres {

static void PrintTo(const CommandControl& cmd_ctl, std::ostream* os) {
    *os << "CommandControl{network_timeout_ms=" << cmd_ctl.network_timeout_ms.count()
        << ", statement_timeout_ms=" << cmd_ctl.statement_timeout_ms.count() << '}';
}

}  // namespace storages::postgres

// NOLINTNEXTLINE(fuchsia-multiple-inheritance)
class PostgrePool : public PostgreSQLBase, public ::testing::WithParamInterface<pg::InitMode> {};

UTEST_P(PostgrePool, ConnectionPool) {
    auto pool = pg::detail::ConnectionPool::Create(
        GetDsnFromEnv(),
        nullptr,
        GetTaskProcessor(),
        "",
        GetParam(),
        {1, 10, 10},
        kCachePreparedStatements,
        {},
        GetTestCmdCtls(),
        {},
        {},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );
    pg::detail::ConnectionPtr conn(nullptr);

    UASSERT_NO_THROW(conn = pool->Acquire(MakeDeadline())) << "Obtained connection from pool";
    CheckConnection(std::move(conn));
}

UTEST_P(PostgrePool, ConnectionPoolInitiallyEmpty) {
    auto pool = pg::detail::ConnectionPool::Create(
        GetDsnFromEnv(),
        nullptr,
        GetTaskProcessor(),
        "",
        GetParam(),
        {0, 1, 10},
        kCachePreparedStatements,
        {},
        GetTestCmdCtls(),
        {},
        {},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );
    pg::detail::ConnectionPtr conn(nullptr);

    UASSERT_NO_THROW(conn = pool->Acquire(MakeDeadline())) << "Obtained connection from empty pool";
    CheckConnection(std::move(conn));
}

UTEST_P(PostgrePool, ConnectionPoolReachedMaxSize) {
    auto pool = pg::detail::ConnectionPool::Create(
        GetDsnFromEnv(),
        nullptr,
        GetTaskProcessor(),
        "",
        GetParam(),
        {1, 1, 10},
        kCachePreparedStatements,
        {},
        GetTestCmdCtls(),
        {},
        {},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );
    pg::detail::ConnectionPtr conn(nullptr);

    UASSERT_NO_THROW(conn = pool->Acquire(MakeDeadline())) << "Obtained connection from pool";
    UEXPECT_THROW(const pg::detail::ConnectionPtr conn2 = pool->Acquire(MakeDeadline()), pg::PoolError)
        << "Pool "
           "reached "
           "max size";

    CheckConnection(std::move(conn));
}

UTEST_P(PostgrePool, ConnectionPoolHighDemand) {
    auto pool = pg::detail::ConnectionPool::Create(
        GetDsnFromEnv(),
        nullptr,
        GetTaskProcessor(),
        "",
        GetParam(),
        {1, 1, 10},
        kCachePreparedStatements,
        {},
        GetTestCmdCtls(),
        {},
        {},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );
    pg::detail::ConnectionPtr conn(nullptr);
    UASSERT_NO_THROW(conn = pool->Acquire(MakeDeadline())) << "Obtained connection from pool";

    const auto n_tasks = engine::impl::GetCreatedTaskCount(engine::current_task::GetTaskProcessor());

    const auto n_acquire_tasks = 10;
    const auto n_pending_tasks = 2;
    concurrent::BackgroundTaskStorage ts{GetTaskProcessor()};
    for (auto i = 0; i < n_acquire_tasks; ++i) {
        ts.AsyncDetach("acquire", [&pool]() {
            UEXPECT_THROW(const pg::detail::ConnectionPtr conn = pool->Acquire(MakeDeadline()), pg::PoolError);
        });
    }
    engine::SleepFor(std::chrono::milliseconds{100});
    ts.CancelAndWait();

    EXPECT_LE(
        engine::impl::GetCreatedTaskCount(engine::current_task::GetTaskProcessor()),
        n_tasks + n_acquire_tasks + n_pending_tasks
    );

    CheckConnection(std::move(conn));
}

UTEST_P(PostgrePool, BlockWaitingOnAvailableConnection) {
    auto pool = pg::detail::ConnectionPool::Create(
        GetDsnFromEnv(),
        nullptr,
        GetTaskProcessor(),
        "",
        GetParam(),
        {1, 1, 10},
        kCachePreparedStatements,
        {},
        GetTestCmdCtls(),
        {},
        {},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );
    pg::detail::ConnectionPtr conn(nullptr);

    UASSERT_NO_THROW(conn = pool->Acquire(MakeDeadline())) << "Obtained connection from pool";
    // Free up connection asynchronously
    engine::DetachUnscopedUnsafe(engine::AsyncNoTracing(
        GetTaskProcessor(),
        [](pg::detail::ConnectionPtr conn) { conn = pg::detail::ConnectionPtr(nullptr); },
        std::move(conn)
    ));
    // NOLINTNEXTLINE(bugprone-use-after-move)
    UASSERT_NO_THROW(conn = pool->Acquire(MakeDeadline()))
        << "Execution blocked because pool reached max size, but connection "
           "found later";

    CheckConnection(std::move(conn));
}

UTEST_P(PostgrePool, PoolInitialSizeExceedMaxSize) {
    UEXPECT_THROW(
        pg::detail::ConnectionPool::Create(
            GetDsnFromEnv(),
            nullptr,
            GetTaskProcessor(),
            "",
            GetParam(),
            {2, 1, 10},
            kCachePreparedStatements,
            {},
            GetTestCmdCtls(),
            {},
            {},
            {},
            dynamic_config::GetDefaultSource(),
            std::make_shared<utils::statistics::MetricsStorage>()
        ),
        pg::InvalidConfig
    ) << "Pool reached max size";
}

UTEST_P(PostgrePool, PoolServerUnavailable) {
    constexpr auto kExpectedAttempts = 2;
    std::shared_ptr<pg::detail::ConnectionPool> pool;
    UASSERT_NO_THROW(
        pool = pg::detail::ConnectionPool::Create(
            GetUnavailableDsn(),
            nullptr,
            GetTaskProcessor(),
            "",
            GetParam(),
            {1, 10, 10},
            kCachePreparedStatements,
            {},
            GetTestCmdCtls(),
            {},
            {},
            {},
            dynamic_config::GetDefaultSource(),
            std::make_shared<utils::statistics::MetricsStorage>()
        )
    );
    // Count only the warm-up attempt and the attempt started by Acquire.
    pg::detail::ConnectionPoolTestHelper::StopMaintainTask(*pool);
    UEXPECT_THROW(const pg::detail::ConnectionPtr conn = pool->Acquire(MakeDeadline()), pg::PoolError) << "Empty pool";

    WaitForFailedConnectionAttempts(*pool, kExpectedAttempts);

    const auto& stats = pool->GetStatistics().connection;
    EXPECT_EQ(stats.open_total.Load(), kExpectedAttempts);
    EXPECT_EQ(stats.active, 0);
    EXPECT_EQ(stats.error_total.Load(), kExpectedAttempts);
}

UTEST_P(PostgrePool, PoolTransaction) {
    auto pool = pg::detail::ConnectionPool::Create(
        GetDsnFromEnv(),
        nullptr,
        GetTaskProcessor(),
        "",
        GetParam(),
        {1, 10, 10},
        kCachePreparedStatements,
        {},
        GetTestCmdCtls(),
        {},
        {},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );
    PoolTransaction(pool);
}

UTEST_P(PostgrePool, PoolAliveIfConnectionExists) {
    auto pool = pg::detail::ConnectionPool::Create(
        GetDsnFromEnv(),
        nullptr,
        GetTaskProcessor(),
        "",
        GetParam(),
        {1, 1, 10},
        kCachePreparedStatements,
        {},
        GetTestCmdCtls(),
        testsuite::PostgresControl{},
        error_injection::Settings{},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );
    pg::detail::ConnectionPtr conn(nullptr);

    UASSERT_NO_THROW(conn = pool->Acquire(MakeDeadline())) << "Obtained connection from pool";
    pool.reset();
    CheckConnection(std::move(conn));
}

UTEST_P(PostgrePool, ConnectionPtrWorks) {
    auto pool = pg::detail::ConnectionPool::Create(
        GetDsnFromEnv(),
        nullptr,
        GetTaskProcessor(),
        "",
        GetParam(),
        {2, 2, 10},
        kCachePreparedStatements,
        {},
        GetTestCmdCtls(),
        testsuite::PostgresControl{},
        error_injection::Settings{},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );
    pg::detail::ConnectionPtr conn(nullptr);

    UASSERT_NO_THROW(conn = pool->Acquire(MakeDeadline())) << "Obtained connection from pool";
    UASSERT_NO_THROW(conn = pool->Acquire(MakeDeadline())) << "Obtained another connection from pool";
    CheckConnection(std::move(conn));

    // We still should have initial count of working connections in the pool
    // NOLINTNEXTLINE(bugprone-use-after-move)
    UASSERT_NO_THROW(conn = pool->Acquire(MakeDeadline())) << "Obtained connection from pool again";
    UASSERT_NO_THROW(conn = pool->Acquire(MakeDeadline())) << "Obtained another connection from pool again";
    pg::detail::ConnectionPtr conn2(nullptr);
    UASSERT_NO_THROW(conn2 = pool->Acquire(MakeDeadline())) << "Obtained connection from pool one more time";
    pool.reset();
    CheckConnection(std::move(conn));
    CheckConnection(std::move(conn2));
}

UTEST_P(PostgrePool, MinPool) {
    auto pool = pg::detail::ConnectionPool::Create(
        GetDsnFromEnv(),
        nullptr,
        GetTaskProcessor(),
        "",
        GetParam(),
        {1, 1, 10},
        kCachePreparedStatements,
        {},
        GetTestCmdCtls(),
        testsuite::PostgresControl{},
        error_injection::Settings{},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );
    const auto& stats = pool->GetStatistics();
    EXPECT_EQ(stats.connection.open_total.Load(), GetParam() == pg::InitMode::kAsync ? 0 : 1);
    EXPECT_EQ(1, stats.connection.active);
    EXPECT_EQ(stats.connection.error_total.Load(), 0);
}

UTEST_P(PostgrePool, WarmUp) {
    constexpr std::size_t kMinPoolSize = 3;
    auto pool = pg::detail::ConnectionPool::Create(
        GetDsnFromEnv(),
        nullptr,
        GetTaskProcessor(),
        "",
        pg::InitMode::kSync,
        {kMinPoolSize, kMinPoolSize, 10},
        kCachePreparedStatements,
        {},
        GetTestCmdCtls(),
        {},
        {},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );

    {
        auto connection = pool->Acquire(MakeDeadline());
        connection->Close();
    }
    ASSERT_EQ(pool->GetStatistics().connection.active, kMinPoolSize - 1);
    ASSERT_EQ(pool->GetStatistics().connection.open_total.Load().value, kMinPoolSize);

    pool->WarmUp(pg::InitMode::kSync);
    EXPECT_EQ(pool->GetStatistics().connection.active, kMinPoolSize);
    EXPECT_EQ(pool->GetStatistics().connection.open_total.Load().value, kMinPoolSize + 1);

    pool->WarmUp(pg::InitMode::kSync);
    EXPECT_EQ(pool->GetStatistics().connection.open_total.Load().value, kMinPoolSize + 1);
}

UTEST_P(PostgrePool, SetSettingsWarmsUpAfterMinSizeIncrease) {
    constexpr std::size_t kMinPoolSize = 3;
    auto pool = pg::detail::ConnectionPool::Create(
        GetDsnFromEnv(),
        nullptr,
        GetTaskProcessor(),
        "",
        GetParam(),
        {0, kMinPoolSize, 10},
        kCachePreparedStatements,
        {},
        GetTestCmdCtls(),
        {},
        {},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );

    EXPECT_EQ(pool->GetStatistics().connection.active, 0);

    pool->SetSettings({kMinPoolSize, kMinPoolSize, 10});
    WaitForPoolSize(pool, kMinPoolSize);

    EXPECT_EQ(pool->GetStatistics().connection.active, kMinPoolSize);
}

UTEST_P(PostgrePool, SetSettingsRefreshesCancelLimit) {
    constexpr std::size_t kInitialMaxPoolSize = 6;
    constexpr std::size_t kUpdatedMaxPoolSize = 2;
    auto pool = pg::detail::ConnectionPool::Create(
        GetDsnFromEnv(),
        nullptr,
        GetTaskProcessor(),
        "",
        GetParam(),
        {0, kInitialMaxPoolSize, 10},
        kCachePreparedStatements,
        {},
        GetTestCmdCtls(),
        {},
        {},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );

    EXPECT_EQ(pg::detail::ConnectionPoolTestHelper::GetCancelLimit(*pool), kInitialMaxPoolSize / 2);

    pool->SetSettings({0, kUpdatedMaxPoolSize, 10});

    EXPECT_EQ(pg::detail::ConnectionPoolTestHelper::GetCancelLimit(*pool), 1);
}

UTEST_P(PostgrePool, ShrinksOverLimitSurplus) {
    constexpr std::size_t kInitialPoolSize = 4;
    constexpr std::size_t kUpdatedMaxPoolSize = 1;
    auto pool = pg::detail::ConnectionPool::Create(
        GetDsnFromEnv(),
        nullptr,
        GetTaskProcessor(),
        "",
        pg::InitMode::kSync,
        {kInitialPoolSize, kInitialPoolSize, 10},
        kCachePreparedStatements,
        {},
        GetTestCmdCtls(),
        {},
        {},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );

    pool->SetSettings({0, kUpdatedMaxPoolSize, 10});
    pg::detail::ConnectionPoolTestHelper::MaintainConnections(*pool);

    EXPECT_EQ(pool->GetStatistics().connection.active, kUpdatedMaxPoolSize);
}

UTEST_P(PostgrePool, KeepsIdleDropLimitWithinMaxSize) {
    constexpr std::size_t kPoolSize = 4;
    auto pool = pg::detail::ConnectionPool::Create(
        GetDsnFromEnv(),
        nullptr,
        GetTaskProcessor(),
        "",
        pg::InitMode::kSync,
        {kPoolSize, kPoolSize, 10},
        kCachePreparedStatements,
        {},
        GetTestCmdCtls(),
        {},
        {},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );

    pool->SetSettings({0, kPoolSize, 10});
    pg::detail::ConnectionPoolTestHelper::MaintainConnections(*pool);

    EXPECT_EQ(pool->GetStatistics().connection.active, kPoolSize - 1);
}

UTEST_F(PostgreSQLBase, MaintenanceRefillsOutdatedPool) {
    constexpr std::size_t kPoolSize = 4;
    auto pool = pg::detail::ConnectionPool::Create(
        GetDsnFromEnv(),
        nullptr,
        GetTaskProcessor(),
        "",
        pg::InitMode::kSync,
        {kPoolSize, kPoolSize, 10},
        kCachePreparedStatements,
        {},
        GetTestCmdCtls(),
        {},
        {},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );

    // Enabling a TTL invalidates all connections created with the old settings.
    auto new_settings = kCachePreparedStatements;
    new_settings.max_ttl = std::chrono::seconds{30};
    pool->SetConnectionSettings(new_settings);
    pg::detail::ConnectionPoolTestHelper::MaintainConnections(*pool);

    // No requests or additional maintenance passes should be needed to refill.
    WaitForPoolSize(pool, 2 * kPoolSize);
    ASSERT_EQ(pool->GetStatistics().connection.drop_total.Load().value, kPoolSize);

    std::vector<pg::detail::ConnectionPtr> connections;
    for (std::size_t i = 0; i < kPoolSize; ++i) {
        connections.push_back(pool->Acquire(MakeDeadline()));
    }
    EXPECT_EQ(pool->GetStatistics().connection.open_total.Load().value, 2 * kPoolSize);
    for (auto& connection : connections) {
        CheckConnection(std::move(connection));
    }
}

UTEST_P(PostgrePool, ConnectionCleanup) {
    auto pool = pg::detail::ConnectionPool::Create(
        GetDsnFromEnv(),
        nullptr,
        GetTaskProcessor(),
        "",
        GetParam(),
        {1, 1, 10},
        kCachePreparedStatements,
        {},
        storages::postgres::DefaultCommandControls(
            pg::CommandControl{std::chrono::milliseconds{100}, std::chrono::seconds{0}},
            {},
            {}
        ),
        testsuite::PostgresControl{},
        error_injection::Settings{},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );

    {
        const auto& stats = pool->GetStatistics();
        EXPECT_EQ(stats.connection.open_total.Load(), GetParam() == pg::InitMode::kAsync ? 0 : 1);
        EXPECT_EQ(1, stats.connection.active);
        EXPECT_EQ(stats.connection.error_total.Load(), 0);
    }
    WaitForPoolSize(pool, 1);
    {
        pg::Transaction trx{pg::detail::ConnectionPtr(nullptr)};
        UEXPECT_NO_THROW(trx = pool->Begin({})) << "Start transaction in a pool";

        const auto& stats = pool->GetStatistics();
        EXPECT_EQ(stats.connection.open_total.Load(), 1);
        EXPECT_EQ(1, stats.connection.active);
        EXPECT_EQ(1, stats.connection.used);
        UEXPECT_THROW(trx.Execute("select pg_sleep(1)"), pg::ConnectionTimeoutError) << "Fail statement on timeout";
        EXPECT_ANY_THROW(trx.Commit()) << "Connection is left in an unusable state";
    }
    {
        const auto& stats = pool->GetStatistics();
        EXPECT_EQ(stats.connection.open_total.Load(), 1);
        EXPECT_EQ(1, stats.connection.active);
        EXPECT_EQ(1, stats.connection.used);
        EXPECT_EQ(stats.connection.drop_total.Load(), 0);
        EXPECT_EQ(stats.connection.error_total.Load(), 0);
    }
}

UTEST_P(PostgrePool, CleanupTaskUseBackgroundFlagAffectsInheritedDeadlinePropagation) {
    if (GetParam() != pg::InitMode::kSync) {
        return;
    }

    // statement_timeout must be shorter than network_timeout so pg_sleep hits
    // QueryCancelled (server-side) rather than ConnectionTimeoutError (client).
    auto background_pool = CreateCleanupPool(
        GetDsnFromEnv(),
        GetTaskProcessor(),
        GetParam(),
        pg::CommandControl{utest::kMaxTestWaitTime, std::chrono::milliseconds{10}}
    );
    const auto background_behavior_errors = TriggerCleanupWithExpiredInheritedDeadline(background_pool);
    EXPECT_EQ(background_behavior_errors, 0) << "Background cleanup task should not inherit expired request deadline";
}

UTEST_P(PostgrePool, QueryCancel) {
    auto pool = pg::detail::ConnectionPool::Create(
        GetDsnFromEnv(),
        nullptr,
        GetTaskProcessor(),
        "",
        GetParam(),
        {1, 1, 10},
        kCachePreparedStatements,
        {},
        storages::postgres::DefaultCommandControls(
            pg::CommandControl{utest::kMaxTestWaitTime, std::chrono::milliseconds{10}},
            {},
            {}
        ),
        testsuite::PostgresControl{},
        error_injection::Settings{},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );
    WaitForPoolSize(pool, 1);
    {
        pg::Transaction trx{pg::detail::ConnectionPtr(nullptr)};
        UASSERT_NO_THROW(trx = pool->Begin({})) << "Start transaction in a pool";

        UEXPECT_THROW(trx.Execute("select pg_sleep(1)"), pg::QueryCancelled) << "Fail statement on timeout";
        UEXPECT_THROW(trx.Commit(), pg::RuntimeError) << "Connection is left in a usable state";
    }
    {
        const auto& stats = pool->GetStatistics();
        EXPECT_EQ(stats.connection.open_total.Load(), 1);
        EXPECT_EQ(1, stats.connection.active);
        EXPECT_EQ(0, stats.connection.used);
        EXPECT_EQ(stats.connection.drop_total.Load(), 0);
        EXPECT_EQ(stats.connection.error_total.Load(), 0);
    }
}

UTEST_P(PostgrePool, SetConnectionSettings) {
    auto pool = pg::detail::ConnectionPool::Create(
        GetDsnFromEnv(),
        nullptr,
        GetTaskProcessor(),
        "",
        GetParam(),
        {1, 1, 10},
        kCachePreparedStatements,
        {},
        GetTestCmdCtls(),
        {},
        {},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );
    pg::detail::ConnectionPtr conn(nullptr);

    UASSERT_NO_THROW(conn = pool->Acquire(MakeDeadline())) << "Obtained connection from pool";
    const auto old_settings_version = conn->GetSettings().version;
    conn = pg::detail::ConnectionPtr{nullptr};

    // force pool to recreate connection by assigning new settings
    auto new_settings = kCachePreparedStatements;
    ++new_settings.max_prepared_cache_size;
    pool->SetConnectionSettings(new_settings);

    UASSERT_NO_THROW(conn = pool->Acquire(MakeDeadline())) << "Obtained connection from pool";
    const auto new_settings_version = conn->GetSettings().version;
    EXPECT_EQ(new_settings_version, old_settings_version + 1);

    CheckConnection(std::move(conn));
}

UTEST_P(PostgrePool, DefaultCmdCtl) {
    using Source = pg::detail::DefaultCommandControlSource;
    const pg::CommandControl custom_cmd_ctl{std::chrono::seconds{2}, std::chrono::seconds{1}};

    auto default_cmd_ctls = pg::DefaultCommandControls(kTestCmdCtl, {}, {});

    auto pool = pg::detail::ConnectionPool::Create(
        GetDsnFromEnv(),
        nullptr,
        GetTaskProcessor(),
        "",
        GetParam(),
        {1, 1, 10},
        kCachePreparedStatements,
        {},
        default_cmd_ctls,
        {},
        {},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );

    EXPECT_EQ(kTestCmdCtl, pool->GetDefaultCommandControl());

    default_cmd_ctls.UpdateDefaultCmdCtl(kTestCmdCtl, Source::kGlobalConfig);
    EXPECT_EQ(kTestCmdCtl, pool->GetDefaultCommandControl());

    default_cmd_ctls.UpdateDefaultCmdCtl(custom_cmd_ctl, Source::kGlobalConfig);
    EXPECT_EQ(custom_cmd_ctl, pool->GetDefaultCommandControl());

    default_cmd_ctls.UpdateDefaultCmdCtl(kTestCmdCtl, Source::kGlobalConfig);
    EXPECT_EQ(kTestCmdCtl, pool->GetDefaultCommandControl());

    default_cmd_ctls.UpdateDefaultCmdCtl(custom_cmd_ctl, Source::kGlobalConfig);
    EXPECT_EQ(custom_cmd_ctl, pool->GetDefaultCommandControl());

    // after this, global config should be ignored
    default_cmd_ctls.UpdateDefaultCmdCtl(kTestCmdCtl, Source::kUser);
    EXPECT_EQ(kTestCmdCtl, pool->GetDefaultCommandControl());

    default_cmd_ctls.UpdateDefaultCmdCtl(custom_cmd_ctl, Source::kGlobalConfig);
    EXPECT_EQ(kTestCmdCtl, pool->GetDefaultCommandControl());

    default_cmd_ctls.UpdateDefaultCmdCtl(custom_cmd_ctl, Source::kUser);
    EXPECT_EQ(custom_cmd_ctl, pool->GetDefaultCommandControl());

    default_cmd_ctls.UpdateDefaultCmdCtl(kTestCmdCtl, Source::kGlobalConfig);
    EXPECT_EQ(custom_cmd_ctl, pool->GetDefaultCommandControl());

    default_cmd_ctls.UpdateDefaultCmdCtl(kTestCmdCtl, Source::kUser);
    EXPECT_EQ(kTestCmdCtl, pool->GetDefaultCommandControl());
}

UTEST_P(PostgrePool, PreparedStatementsDisabledOverrideCommandControl) {
    auto pool = pg::detail::ConnectionPool::Create(
        GetDsnFromEnv(),
        nullptr,
        GetTaskProcessor(),
        "",
        GetParam(),
        {1, 1, 10},
        kCachePreparedStatements,
        {},
        storages::postgres::DefaultCommandControls(
            pg::CommandControl{
                std::chrono::milliseconds{100},
                std::chrono::milliseconds{10},
                pg::CommandControl::PreparedStatementsOptionOverride::kDisabled
            },
            {},
            {}
        ),
        testsuite::PostgresControl{},
        error_injection::Settings{},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );
    {
        pg::detail::ConnectionPtr conn(nullptr);

        UASSERT_NO_THROW(conn = pool->Acquire(MakeDeadline()));

        const auto old_stats = conn->GetStatsAndReset();
        UEXPECT_NO_THROW(conn->Execute("select 1"));

        const auto stats = conn->GetStatsAndReset();
        EXPECT_EQ(stats.prepared_statements_current, old_stats.prepared_statements_current);
    }
}

UTEST_P(PostgrePool, PreparedStatementsEnabledOverrideCommandControl) {
    auto pool = pg::detail::ConnectionPool::Create(
        GetDsnFromEnv(),
        nullptr,
        GetTaskProcessor(),
        "",
        GetParam(),
        {1, 1, 10},
        kNoPreparedStatements,
        {},
        storages::postgres::DefaultCommandControls(
            pg::CommandControl{
                std::chrono::milliseconds{100},
                std::chrono::milliseconds{10},
                pg::CommandControl::PreparedStatementsOptionOverride::kEnabled
            },
            {},
            {}
        ),
        testsuite::PostgresControl{},
        error_injection::Settings{},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );
    {
        pg::detail::ConnectionPtr conn(nullptr);

        UASSERT_NO_THROW(conn = pool->Acquire(MakeDeadline()));

        const auto old_stats = conn->GetStatsAndReset();
        UEXPECT_NO_THROW(conn->Execute("select 1"));

        const auto stats = conn->GetStatsAndReset();
        EXPECT_GT(stats.prepared_statements_current, old_stats.prepared_statements_current);
    }
}

UTEST_P(PostgrePool, CheckUserTypes) {
    std::shared_ptr<pg::detail::ConnectionPool> pool;
    auto conn_settings = kCachePreparedStatements;
    conn_settings.user_types = pg::ConnectionSettings::kUserTypesEnforced;
    UEXPECT_THROW(
        pool = pg::detail::ConnectionPool::Create(
            GetDsnFromEnv(),
            nullptr,
            GetTaskProcessor(),
            "",
            GetParam(),
            {1, 10, 10},
            conn_settings,
            {},
            GetTestCmdCtls(),
            {},
            {},
            {},
            dynamic_config::GetDefaultSource(),
            std::make_shared<utils::statistics::MetricsStorage>()
        ),
        pg::UserTypeError
    );
}

UTEST_P(PostgrePool, ForQueryQueueMoveAssign) {
    if (GetParam() != pg::InitMode::kSync) {
        return;
    }

    auto pool = pg::detail::ConnectionPool::Create(
        GetDsnFromEnv(),
        nullptr,
        GetTaskProcessor(),
        "",
        GetParam(),
        {2, 2, 10},
        kCachePreparedStatements,
        {},
        GetTestCmdCtls(),
        {},
        {},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );

    constexpr pg::CommandControl kDefaultCC{utest::kMaxTestWaitTime, utest::kMaxTestWaitTime};
    auto conn = pool->Acquire(MakeDeadline());
    conn->AssertPipelineActive();

    pg::QueryQueue query_queue{kDefaultCC, std::move(conn)};
    query_queue.Push(kDefaultCC, "SELECT 1");

    pg::QueryQueue other_queue{kDefaultCC, pool->Acquire(MakeDeadline())};
    other_queue.Push(kDefaultCC, "SELECT 2");

    other_queue = std::move(query_queue);
    std::vector<pg::ResultSet> result{};
    UEXPECT_NO_THROW(result = other_queue.Collect(utest::kMaxTestWaitTime));

    ASSERT_EQ(result.size(), 1);
    EXPECT_EQ(result.front().AsSingleRow<int>(), 1 /* from the moved-from query queue, SELECT 2 should be discarded */);
}

UTEST_P(PostgrePool, ForQueryQueueBeingNonTransactional) {
    if (GetParam() != pg::InitMode::kSync) {
        return;
    }

    auto pool = pg::detail::ConnectionPool::Create(
        GetDsnFromEnv(),
        nullptr,
        GetTaskProcessor(),
        "",
        GetParam(),
        {1, 1, 10},
        kCachePreparedStatements,
        {},
        GetTestCmdCtls(),
        {},
        {},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );

    constexpr pg::CommandControl kDefaultCC{utest::kMaxTestWaitTime, utest::kMaxTestWaitTime};

    auto conn = pool->Acquire(MakeDeadline());
    conn->AssertPipelineActive();
    // We pool the same connection, so creating a temporary table is fine
    conn->Execute("CREATE TEMP TABLE qq_non_transactional_test(id INT PRIMARY KEY)");

    {
        pg::QueryQueue query_queue{kDefaultCC, std::move(conn)};
        // This query will fail
        query_queue.Push(kDefaultCC, "SELECT $1/$2", 1, 0);
        // But this one will be executed successfully nonetheless
        query_queue.Push(kDefaultCC, "INSERT INTO qq_non_transactional_test(id) VALUES($1)", 1);

        std::vector<pg::ResultSet> result{};
        EXPECT_ANY_THROW(result = query_queue.Collect(kDefaultCC.network_timeout_ms));
    }

    const auto inserted_values =
        pool->Acquire(MakeDeadline())
            ->Execute("SELECT id FROM qq_non_transactional_test")
            .AsContainer<std::vector<int>>();
    ASSERT_EQ(inserted_values.size(), 1);
    EXPECT_EQ(inserted_values.front(), 1);
}

UTEST_P(PostgrePool, QueryQueueFailedCollectReleasesPoolSlotSynchronously) {
    if (GetParam() != pg::InitMode::kSync) {
        return;
    }

    auto pool = pg::detail::ConnectionPool::Create(
        GetDsnFromEnv(),
        nullptr,
        GetTaskProcessor(),
        "",
        GetParam(),
        {1, 1, 10},
        kCachePreparedStatements,
        {},
        GetTestCmdCtls(),
        {},
        {},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );

    constexpr pg::CommandControl kDefaultCC{utest::kMaxTestWaitTime, utest::kMaxTestWaitTime};

    auto conn = pool->Acquire(MakeDeadline());
    conn->Execute("CREATE TEMP TABLE qq_sync_release_test(id INT PRIMARY KEY)");

    {
        pg::QueryQueue query_queue{kDefaultCC, std::move(conn)};
        query_queue.Push(kDefaultCC, "SELECT $1/$2", 1, 0);
        query_queue.Push(kDefaultCC, "INSERT INTO qq_sync_release_test(id) VALUES($1)", 1);

        std::vector<pg::ResultSet> result{};
        EXPECT_ANY_THROW(result = query_queue.Collect(kDefaultCC.network_timeout_ms));
    }

    EXPECT_EQ(pool->GetStatistics().connection.used, 0)
        << "QueryQueue::Collect must reset the connection before returning it to the pool. "
           "Otherwise Release() schedules async pg_cleanup and keeps connection.used > 0 until "
           "background cleanup finishes, which races with the next Acquire().";

    const auto inserted_values =
        pool->Acquire(MakeDeadline())->Execute("SELECT id FROM qq_sync_release_test").AsContainer<std::vector<int>>();
    ASSERT_EQ(inserted_values.size(), 1);
    EXPECT_EQ(inserted_values.front(), 1);
}

UTEST_P(PostgrePool, ConnectionRateLimitSkipsHealthyPool) {
    constexpr std::size_t kHugeConnectingIntervalMs = 60'000;

    auto pool = pg::detail::ConnectionPool::Create(
        GetDsnFromEnv(),
        nullptr,
        GetTaskProcessor(),
        "",
        GetParam(),
        pg::PoolSettings{1, 4, 10, 0, kHugeConnectingIntervalMs},
        kCachePreparedStatements,
        {},
        GetTestCmdCtls(),
        {},
        {},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );

    pg::detail::ConnectionPtr conn1(nullptr);
    UASSERT_NO_THROW(conn1 = pool->Acquire(MakeDeadline())) << "Obtained initial connection from pool";

    pg::detail::ConnectionPtr conn2(nullptr);
    UASSERT_NO_THROW(conn2 = pool->Acquire(MakeDeadline()))
        << "Second acquire grows the healthy pool without being "
           "throttled";

    pg::detail::ConnectionPtr conn3(nullptr);
    UASSERT_NO_THROW(conn3 = pool->Acquire(MakeDeadline()))
        << "Third acquire also grows the healthy pool: the rate limiter is "
           "bypassed because there are no recent connection errors";

    EXPECT_EQ(pool->GetStatistics().connection.rate_limit_throttled.Load(), 0)
        << "A healthy pool must never be throttled by "
           "the connecting rate limiter";

    CheckConnection(std::move(conn1));
    CheckConnection(std::move(conn2));
    CheckConnection(std::move(conn3));
}

UTEST_P(PostgrePool, ConnectionRateLimitThrottlesAfterFailedCleanup) {
    constexpr std::size_t kHugeConnectingIntervalMs = 60'000;

    // A short per-statement network timeout is what turns the statements below
    // into dirty connections (they abort with ConnectionTimeoutError while
    // `pg_sleep` is still running server-side).
    //
    // It must NOT be used as the pool's default command control: the same
    // `network_timeout_ms` also governs connection acquisition/establishment in
    // Begin()/Acquire() (via GetExecuteTimeout()). With min_size == 0 the first
    // Begin() has to establish a real connection, and under slow CI that easily
    // takes longer than 100ms, making Begin() spuriously throw PoolError and
    // cascading into the rest of the test failing. So we keep a generous default
    // network timeout for acquisition and pass the short timeout only to the
    // statements that must time out.
    constexpr pg::CommandControl kDirtyStatementCc{std::chrono::milliseconds{100}, std::chrono::seconds{0}};

    auto pool = CreateCleanupPool(
        GetDsnFromEnv(),
        GetTaskProcessor(),
        GetParam(),
        pg::CommandControl{std::chrono::seconds{5}, std::chrono::seconds{30}},
        pg::PoolSettings{0, 3, 10, 0, kHugeConnectingIntervalMs}
    );

    const auto errors_before = pool->GetStatistics().connection.error_total.Load();
    {
        pg::Transaction dirty_transaction1{pg::detail::ConnectionPtr(nullptr)};
        pg::Transaction dirty_transaction2{pg::detail::ConnectionPtr(nullptr)};
        UEXPECT_NO_THROW(dirty_transaction1 = pool->Begin({}));
        UEXPECT_NO_THROW(dirty_transaction2 = pool->Begin({}));

        UEXPECT_THROW(dirty_transaction1.Execute(kDirtyStatementCc, "select pg_sleep(10)"), pg::ConnectionTimeoutError);
        UEXPECT_THROW(dirty_transaction2.Execute(kDirtyStatementCc, "select pg_sleep(10)"), pg::ConnectionTimeoutError);

        EXPECT_ANY_THROW(dirty_transaction1.Commit());
        EXPECT_ANY_THROW(dirty_transaction2.Commit());
    }
    WaitCleanupFinished(pool);

    ASSERT_EQ(pool->GetStatistics().connection.error_total.Load(), errors_before + pg::Rate{1})
        << "Failed dirty connection cleanup "
           "must increment error_total";

    pg::detail::ConnectionPtr conn1(nullptr);
    UASSERT_NO_THROW(conn1 = pool->Acquire(MakeDeadline())) << "Obtained cleaned connection";

    pg::detail::ConnectionPtr conn2(nullptr);
    UASSERT_NO_THROW(conn2 = pool->Acquire(MakeDeadline()))
        << "First connection after failed cleanup is created while "
           "a token is available";

    const auto throttled_before = pool->GetStatistics().connection.rate_limit_throttled.Load();

    constexpr auto kShortDeadline = std::chrono::milliseconds{200};
    UEXPECT_THROW(
        [[maybe_unused]] const auto conn3 = pool->Acquire(engine::Deadline::FromDuration(kShortDeadline)),
        pg::PoolError
    ) << "Second connection after failed cleanup must be throttled by the rate limiter";

    EXPECT_EQ(pool->GetStatistics().connection.rate_limit_throttled.Load(), throttled_before + pg::Rate{1})
        << "rate_limit_throttled "
           "must increment after "
           "failed cleanup "
           "increments recent "
           "connection errors";

    CheckConnection(std::move(conn1));
    CheckConnection(std::move(conn2));
}

UTEST_P(PostgrePool, ConnectionRateLimitThrottlesUnderStress) {
    constexpr std::size_t kHugeConnectingIntervalMs = 60'000;

    auto pool = pg::detail::ConnectionPool::Create(
        GetDsnFromEnv(),
        nullptr,
        GetTaskProcessor(),
        "",
        GetParam(),
        pg::PoolSettings{0, 4, 10, 0, kHugeConnectingIntervalMs},
        kCachePreparedStatements,
        {},
        GetTestCmdCtls(),
        {},
        {},
        {},
        dynamic_config::GetDefaultSource(),
        std::make_shared<utils::statistics::MetricsStorage>()
    );

    const auto errors_before = pool->GetStatistics().connection.error_total.Load();
    {
        pg::detail::ConnectionPtr broken(nullptr);
        UASSERT_NO_THROW(broken = pool->Acquire(MakeDeadline())) << "Acquire connection to break it";
        broken->Close();
    }
    ASSERT_EQ(pool->GetStatistics().connection.error_total.Load(), errors_before + pg::Rate{1})
        << "Releasing a closed connection must "
           "increment error_total";

    pg::detail::ConnectionPtr conn1(nullptr);
    UASSERT_NO_THROW(conn1 = pool->Acquire(MakeDeadline()))
        << "First connection after stress is created while a token "
           "is available";

    const auto throttled_before = pool->GetStatistics().connection.rate_limit_throttled.Load();

    constexpr auto kShortDeadline = std::chrono::milliseconds{200};
    UEXPECT_THROW(
        [[maybe_unused]] const auto conn2 = pool->Acquire(engine::Deadline::FromDuration(kShortDeadline)),
        pg::PoolError
    ) << "Second acquire must be throttled by the rate limiter under stress";

    EXPECT_EQ(pool->GetStatistics().connection.rate_limit_throttled.Load(), throttled_before + pg::Rate{1})
        << "rate_limit_throttled "
           "must increment when "
           "throttling under stress";

    CheckConnection(std::move(conn1));
}

INSTANTIATE_UTEST_SUITE_P(
    PoolTests,
    PostgrePool,
    ::testing::Values(pg::InitMode::kAsync, pg::InitMode::kSync),
    [](const testing::TestParamInfo<PostgrePool::ParamType>& info) {
        if (info.param == pg::InitMode::kAsync) {
            return "Async";
        } else {
            return "Sync";
        }
    }
);

USERVER_NAMESPACE_END
