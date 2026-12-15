#include <storages/mongo/cdriver/pool_impl.hpp>

#include <algorithm>
#include <limits>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include <bson/bson.h>
#include <fmt/chrono.h>
#include <fmt/format.h>
#include <mongoc/mongoc.h>

#include <userver/clients/dns/resolver.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/formats/bson.hpp>
#include <userver/formats/json/inline.hpp>
#include <userver/formats/json/value.hpp>
#include <userver/logging/log.hpp>
#include <userver/server/request/task_inherited_data.hpp>
#include <userver/testsuite/testpoint.hpp>
#include <userver/tracing/span.hpp>
#include <userver/tracing/tags.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/datetime_light.hpp>
#include <userver/utils/fast_scope_guard.hpp>
#include <userver/utils/impl/userver_experiments.hpp>
#include <userver/utils/rand.hpp>
#include <userver/utils/traceful_exception.hpp>

#include <storages/mongo/cdriver/async_stream.hpp>
#include <storages/mongo/stats.hpp>
#include <userver/storages/mongo/exception.hpp>
#include <userver/storages/mongo/mongo_error.hpp>

#include <dynamic_config/variables/USERVER_DEADLINE_PROPAGATION_ENABLED.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::mongo::impl::cdriver {
namespace {

using RealMilliseconds = std::chrono::duration<double, std::milli>;

[[maybe_unused]] void MongocCoroFrieldlyUsleep(int64_t usec, void*) noexcept {
    UASSERT(usec >= 0);
    if (engine::current_task::IsTaskProcessorThread()) {
        // we're not sure how it'll behave with interruptible sleeps
        engine::SleepFor(std::chrono::microseconds{usec});
    } else {
        ::usleep(usec);
    }
}

const std::string kMaintenanceTaskName = "mongo_maintenance";
constexpr size_t kIdleConnectionDropRate = 1;

double GenerateConnectionLifetimeFactor() {
    auto factor = utils::RandRange(0.5, 1.0);
    TESTPOINT_CALLBACK(
        "mongo-connection-lifetime",
        formats::json::MakeObject("factor", factor),
        [&factor](const formats::json::Value& data) { factor = data["factor"].As<double>(); }
    );
    return factor;
}

std::size_t LiveConnectionLimit(std::size_t max_size) {
    // Allow one replacement generation while retired connections are closing.
    return max_size + std::min(max_size, std::numeric_limits<std::size_t>::max() - max_size);
}

int32_t CheckedDurationMs(const std::chrono::milliseconds& timeout, const char* name) {
    auto timeout_ms = timeout.count();
    if (timeout_ms < 0 || timeout_ms > std::numeric_limits<int32_t>::max()) {
        throw InvalidConfigException("Bad value ") << timeout_ms << "ms for '" << name << '\'';
    }
    return timeout_ms;
}

int32_t CheckedDurationSeconds(const std::chrono::seconds& timeout, const char* name) {
    auto timeout_sec = timeout.count();
    if (timeout_sec < 0 || timeout_sec > std::numeric_limits<int32_t>::max()) {
        throw InvalidConfigException("Bad value ") << timeout_sec << "s for '" << name << '\'';
    }
    return timeout_sec;
}

#ifdef MONGOC_BULKWRITE_H

constexpr std::int32_t kBulkWriteMinWireVersion = 25;

std::optional<std::int32_t> GetMaxWireVersion(mongoc_client_t* client) {
    MongoError error;
    const ServerDescriptionPtr description{
        mongoc_client_select_server(client, /*for_writes=*/true, /*prefs=*/nullptr, error.GetNative())
    };
    if (!description) {
        LOG_LIMITED_WARNING() << "Cannot detect MongoDB server version: " << error.Message();
        return std::nullopt;
    }

    const bson_t* hello_response = mongoc_server_description_hello_response(description.get());
    bson_iter_t iter;
    if (!hello_response || !bson_iter_init_find(&iter, hello_response, "maxWireVersion") ||
        !BSON_ITER_HOLDS_INT32(&iter))
    {
        LOG_LIMITED_WARNING() << "No 'maxWireVersion' in the MongoDB server handshake response";
        return std::nullopt;
    }
    return bson_iter_int32(&iter);
}

#endif  // MONGOC_BULKWRITE_H

bool HasOption(const UriPtr& uri, const char* opt) {
    const bson_t* options = mongoc_uri_get_options(uri.get());
    bson_iter_t it;
    return bson_iter_init_find_case(&it, options, opt);
}

UriPtr MakeUri(const std::string& pool_id, const std::string& uri_string, const PoolConfig& config) {
    MongoError parse_error;
    UriPtr uri(mongoc_uri_new_with_error(uri_string.c_str(), parse_error.GetNative()));
    if (!uri) {
        throw InvalidConfigException("Bad MongoDB uri for pool '") << pool_id << "': " << parse_error.Message();
    }
    mongoc_uri_set_option_as_int32(
        uri.get(),
        MONGOC_URI_CONNECTTIMEOUTMS,
        CheckedDurationMs(config.conn_timeout, MONGOC_URI_CONNECTTIMEOUTMS)
    );
    if (utils::impl::kServerSelectionTimeoutExperiment.IsEnabled()) {
        mongoc_uri_set_option_as_int32(uri.get(), MONGOC_URI_SERVERSELECTIONTIMEOUTMS, 3000);
    }
    mongoc_uri_set_option_as_int32(
        uri.get(),
        MONGOC_URI_SOCKETTIMEOUTMS,
        CheckedDurationMs(config.so_timeout, MONGOC_URI_SOCKETTIMEOUTMS)
    );
    if (config.local_threshold) {
        mongoc_uri_set_option_as_int32(
            uri.get(),
            MONGOC_URI_LOCALTHRESHOLDMS,
            CheckedDurationMs(*config.local_threshold, MONGOC_URI_LOCALTHRESHOLDMS)
        );
    }
    if (config.max_replication_lag) {
        const auto max_repl_lag_sec = std::chrono::duration_cast<std::chrono::seconds>(*config.max_replication_lag);
        if (max_repl_lag_sec.count() < MONGOC_SMALLEST_MAX_STALENESS_SECONDS) {
            throw InvalidConfigException("Invalid max replication lag "
            ) << max_repl_lag_sec.count()
              << "s, must be at least " << MONGOC_SMALLEST_MAX_STALENESS_SECONDS << 's';
        }
        mongoc_uri_set_option_as_int32(
            uri.get(),
            MONGOC_URI_MAXSTALENESSSECONDS,
            CheckedDurationSeconds(max_repl_lag_sec, MONGOC_URI_MAXSTALENESSSECONDS)
        );
    }

    // Don't retry operation with single threaded mongo topology
    // It does usleep() in mongoc_topology_select_server_id()
    if (!HasOption(uri, MONGOC_URI_RETRYREADS)) {
        mongoc_uri_set_option_as_bool(uri.get(), MONGOC_URI_RETRYREADS, false);
    }

    // TODO: mongoc 1.15 has changed default of retryWrites to true but it
    // doesn't play well with mongos over standalone instance (testsuite)
    // TAXICOMMON-1455
    if (!HasOption(uri, MONGOC_URI_RETRYWRITES)) {
        mongoc_uri_set_option_as_bool(uri.get(), MONGOC_URI_RETRYWRITES, false);
    }

    return uri;
}

std::string MakeQueueDeadlineMessage(std::optional<engine::Deadline::Duration> inherited_timeout) {
    if (!inherited_timeout) {
        return {};
    }
    return fmt::format(
        "Queue timeout set by deadline propagation: {}. ",
        std::chrono::duration_cast<std::chrono::milliseconds>(*inherited_timeout)
    );
}

void HandleCancellations(
    engine::Deadline& queue_deadline,
    std::optional<engine::Deadline::Duration>& inherited_timeout
) {
    const auto inherited_deadline = server::request::GetTaskInheritedDeadline();

    if (inherited_deadline < queue_deadline) {
        queue_deadline = inherited_deadline;
        inherited_timeout = inherited_deadline.TimeLeftApprox();
        if (*inherited_timeout <= std::chrono::seconds{0}) {
            throw CancelledException(CancelledException::ByDeadlinePropagation{});
        }
    }

    if (engine::current_task::ShouldCancel()) {
        throw CancelledException("Operation cancelled: ") << ToString(engine::current_task::CancellationReason());
    }
}

stats::ConnStats& GetStats(void* stats_ptr) {
    UASSERT(stats_ptr);
    return *reinterpret_cast<stats::ConnStats*>(stats_ptr);
}

void CommandSucceeded(const mongoc_apm_command_succeeded_t* event) {
    auto& stats = GetStats(mongoc_apm_command_succeeded_get_context(event));
    stats.event_stats.success += utils::statistics::Rate{1};
}

void CommandFailed(const mongoc_apm_command_failed_t* event) {
    auto& stats = GetStats(mongoc_apm_command_failed_get_context(event));
    stats.event_stats.failed += utils::statistics::Rate{1};
}

void HeartbeatStarted(const mongoc_apm_server_heartbeat_started_t* event) {
    auto& stats = GetStats(mongoc_apm_server_heartbeat_started_get_context(event));
    ++stats.apm_stats->heartbeats.start;
    LOG_LIMITED_DEBUG() << mongoc_apm_server_heartbeat_started_get_host(event)->host_and_port << " heartbeat started";
    stats.apm_stats->heartbeats.hb_started = std::chrono::steady_clock::now();
}

void HeartbeatFinished(stats::ConnStats& stats) {
    auto* span = tracing::Span::CurrentSpanUnchecked();
    if (span) {
        auto diff = std::chrono::duration_cast<
            RealMilliseconds>(std::chrono::steady_clock::now() - stats.apm_stats->heartbeats.hb_started);
        span->AddTag("heartbeat_time", diff.count());
    }
}

void HeartbeatSuccess(const mongoc_apm_server_heartbeat_succeeded_t* event) {
    auto& stats = GetStats(mongoc_apm_server_heartbeat_succeeded_get_context(event));
    ++stats.apm_stats->heartbeats.success;
    LOG_LIMITED_DEBUG()
        << mongoc_apm_server_heartbeat_succeeded_get_host(event)->host_and_port << " heartbeat succeeded";
    HeartbeatFinished(stats);
}

void HeartbeatFailed(const mongoc_apm_server_heartbeat_failed_t* event) {
    auto& stats = GetStats(mongoc_apm_server_heartbeat_failed_get_context(event));
    ++stats.apm_stats->heartbeats.failed;

    MongoError error;
    mongoc_apm_server_heartbeat_failed_get_error(event, error.GetNative());
    LOG_LIMITED_WARNING()
        << mongoc_apm_server_heartbeat_failed_get_host(event)->host_and_port
        << " heartbeat failed with error: " << error.Message();
    HeartbeatFinished(stats);
}

bool HasReadableServer(const mongoc_topology_description_t* td, mongoc_read_prefs_t* prefs) {
#if MONGOC_CHECK_VERSION(1, 17, 0)
    return mongoc_topology_description_has_readable_server(td, prefs);
#else
    return mongoc_topology_description_has_readable_server(const_cast<mongoc_topology_description_t*>(td), prefs);
#endif
}

bool HasWritableServer(const mongoc_topology_description_t* td) {
#if MONGOC_CHECK_VERSION(1, 17, 0)
    return mongoc_topology_description_has_writable_server(td);
#else
    return mongoc_topology_description_has_writable_server(const_cast<mongoc_topology_description_t*>(td));
#endif
}

std::string CreateTopologyChangeMessage(const mongoc_apm_topology_changed_t* event) {
    const mongoc_topology_description_t* prev_td = mongoc_apm_topology_changed_get_previous_description(event);
    const mongoc_topology_description_t* new_td = mongoc_apm_topology_changed_get_new_description(event);
    std::size_t nprev_server_desc{0};
    mongoc_server_description_t** prev_sds = mongoc_topology_description_get_servers(prev_td, &nprev_server_desc);
    std::size_t nnew_server_desc{0};
    mongoc_server_description_t** new_sds = mongoc_topology_description_get_servers(new_td, &nnew_server_desc);

    const utils::FastScopeGuard server_descriptions_guard{[&]() noexcept {
        mongoc_server_descriptions_destroy_all(prev_sds, nprev_server_desc);
        mongoc_server_descriptions_destroy_all(new_sds, nnew_server_desc);
    }};

    std::string topology_msg{fmt::format(
        "Topology changed: {} -> {}",
        mongoc_topology_description_type(prev_td),
        mongoc_topology_description_type(new_td)
    )};

    if (nprev_server_desc > 0) {
        topology_msg.append("\nPrevious servers:\n");
        for (std::size_t i = 0; i < nprev_server_desc; ++i) {
            auto server_name = fmt::format(
                "{} {},",
                mongoc_server_description_type(prev_sds[i]),
                mongoc_server_description_host(prev_sds[i])->host_and_port
            );
            topology_msg.append(fmt::to_string(server_name));
        }
    }

    if (nnew_server_desc > 0) {
        topology_msg.append("\nNew servers:\n");
        for (std::size_t i = 0; i < nnew_server_desc; ++i) {
            auto server_name = fmt::format(
                "{} {},",
                mongoc_server_description_type(new_sds[i]),
                mongoc_server_description_host(new_sds[i])->host_and_port
            );
            topology_msg.append(fmt::to_string(server_name));
        }
    }

    mongoc_read_prefs_t* prefs = mongoc_read_prefs_new(MONGOC_READ_SECONDARY);
    const utils::FastScopeGuard prefs_guard{[&prefs]() noexcept { mongoc_read_prefs_destroy(prefs); }};

    if (HasReadableServer(new_td, prefs)) {
        topology_msg.append("\nSecondary AVAILABLE\n");
    } else {
        topology_msg.append("\nSecondary UNAVAILABLE\n");
    }

    if (HasWritableServer(new_td)) {
        topology_msg.append("Primary AVAILABLE");
    } else {
        topology_msg.append("Primary UNAVAILABLE");
    }

    return topology_msg;
}

void TopologyChanged(const mongoc_apm_topology_changed_t* event) {
    auto& stats = GetStats(mongoc_apm_topology_changed_get_context(event));
    ++stats.apm_stats->topology.changed;

    LOG_INFO() << CreateTopologyChangeMessage(event);
}

void TopologyOpening(const mongoc_apm_topology_opening_t*) {
    LOG_DEBUG() << "The driver initializes a mongoc_topology_description_t";
}

void TopologyClosed(const mongoc_apm_topology_closed_t*) {
    LOG_DEBUG() << "The driver stops monitoring a server topology and destroys it";
}

}  // namespace

CDriverPoolImpl::Connection::Connection(
    ClientPtr client,
    stats::ApmStats* apm_stats,
    std::int64_t epoch,
    engine::SemaphoreLock slot,
    double lifetime_factor
)
    : slot_(std::move(slot)),
      epoch_(epoch),
      created_at_(utils::datetime::SteadyNow()),
      lifetime_factor_(lifetime_factor),
      client_(std::move(client))
{
    UASSERT(client_);
    UASSERT(apm_stats);
    stats_.apm_stats = apm_stats;
}

bool CDriverPoolImpl::Connection::IsExpired(std::chrono::seconds max_lifetime) const noexcept {
    return max_lifetime != std::chrono::seconds::zero() &&
           utils::datetime::SteadyNow() - created_at_ >= max_lifetime * lifetime_factor_;
}

CDriverPoolImpl::CDriverPoolImpl(
    utils::ResourceScopeStorage& scopes,
    std::string id,
    const std::string& uri_string,
    const PoolConfig& config,
    clients::dns::Resolver* dns_resolver,
    dynamic_config::Source config_source
)
    : PoolImpl(scopes, std::move(id), config, config_source),
      app_name_(config.app_name),
      init_data_{dns_resolver, {}},
      max_size_(config.pool_settings.max_size),
      idle_limit_(config.pool_settings.idle_limit),
      max_connection_lifetime_(config.pool_settings.max_connection_lifetime.value_or(std::chrono::seconds::zero())),
      queue_timeout_(config.queue_timeout),
      size_(0),
      in_use_semaphore_(config.pool_settings.max_size),
      connecting_semaphore_(config.pool_settings.connecting_limit),
      live_connections_semaphore_(LiveConnectionLimit(config.pool_settings.max_size)),
      pool_config_(config),
      // FP?: pointer magic in boost.lockfree
      // NOLINTNEXTLINE(clang-analyzer-cplusplus.NewDeleteLeaks)
      queue_(config.pool_settings.max_size) {
    (void)&kInitMongoc;
    GlobalInitializer::LogInitWarningsOnce();

    SetConnectionString(uri_string);

    std::size_t i = 0;
    try {
        const tracing::Span span("mongo_prepopulate");
        LOG_INFO() << "Creating " << config.pool_settings.initial_size << " mongo connections";
        for (; i < config.pool_settings.initial_size; ++i) {
            engine::SemaphoreLock lock(in_use_semaphore_);
            Push(Create(engine::SemaphoreLock(live_connections_semaphore_)));
            lock.Release();
        }
    } catch (const std::exception& ex) {
        LOG_ERROR() << fmt::format(
            "Mongo pool was not fully prepopulated. Expected {} connections, but "
            "{} were created. Error: {}",
            config.pool_settings.initial_size,
            i,
            ex.what()
        );
    }

    maintenance_task_
        .Start(kMaintenanceTaskName, {config.maintenance_period, {utils::PeriodicTask::Flags::kStrong}}, [this] {
            DoMaintenance();
        });

    // Must be the last line: UpdateAndListen synchronously calls virtual SetPoolSettings.
    SubscribeToConfig(scopes);
}

CDriverPoolImpl::~CDriverPoolImpl() {
    const tracing::Span span("mongo_destroy");
    maintenance_task_.Stop();
    close_tasks_.CancelAndWait();
}

size_t CDriverPoolImpl::InUseApprox() const {
    auto max_size = max_size_.load();
    auto remaining = in_use_semaphore_.RemainingApprox();
    if (max_size < remaining) {
        // Possible during max_size_ change
        max_size = remaining;
    }
    return max_size - remaining;
}

size_t CDriverPoolImpl::SizeApprox() const { return size_.load(); }

size_t CDriverPoolImpl::MaxSize() const { return max_size_.load(); }

const stats::ApmStats& CDriverPoolImpl::GetApmStats() const { return apm_stats_; }

void CDriverPoolImpl::SetMaxSize(size_t max_size) { max_size_ = max_size; }

const std::optional<std::chrono::seconds>& CDriverPoolImpl::GetMaxReplicationLag() const {
    return pool_config_.max_replication_lag;
}

void CDriverPoolImpl::SetPoolSettings(const PoolSettings& pool_settings) {
    max_connection_lifetime_ = pool_settings.max_connection_lifetime.value_or(std::chrono::seconds::zero());
    SetMaxSize(pool_settings.max_size);
    idle_limit_ = pool_settings.idle_limit;
    in_use_semaphore_.SetCapacity(pool_settings.max_size);
    connecting_semaphore_.SetCapacity(pool_settings.connecting_limit);
    live_connections_semaphore_.SetCapacity(LiveConnectionLimit(pool_settings.max_size));
    connection_available_.Send();
}

bool CDriverPoolImpl::IsBulkWriteSupported() const {
    return bulk_write_support_.load(std::memory_order_relaxed) == BulkWriteSupport::kSupported;
}

void CDriverPoolImpl::MarkBulkWriteUnsupported() {
    if (bulk_write_support_.exchange(BulkWriteSupport::kUnsupported, std::memory_order_relaxed) !=
        BulkWriteSupport::kSupported)
    {
        return;
    }

    LOG_WARNING()
        << "MongoDB server of pool '" << Id()
        << "' does not support the 'bulkWrite' command, MongoDB 8.0 or newer is required. Operations that "
           "are implemented via 'bulkWrite' fall back to the plain commands, max_server_time is ignored "
           "for them";
}

void CDriverPoolImpl::RecheckBulkWriteSupport([[maybe_unused]] mongoc_client_t* client) {
#ifdef MONGOC_BULKWRITE_H
    if (bulk_write_support_.load(std::memory_order_relaxed) != BulkWriteSupport::kUnknown) {
        return;
    }

    const auto max_wire_version = GetMaxWireVersion(client);
    if (!max_wire_version) {
        return;
    }

    const auto support =
        *max_wire_version >= kBulkWriteMinWireVersion ? BulkWriteSupport::kSupported : BulkWriteSupport::kUnsupported;
    auto expected = BulkWriteSupport::kUnknown;
    if (bulk_write_support_.compare_exchange_strong(expected, support, std::memory_order_relaxed) &&
        support == BulkWriteSupport::kSupported)
    {
        LOG_INFO()
            << "MongoDB server of pool '" << Id()
            << "' supports the 'bulkWrite' command, the operations that use it are enabled";
    }
#endif
}

void CDriverPoolImpl::SetConnectionString(const std::string& connection_string) {
    if (orig_connection_string_ == connection_string) {
        // not changed
        return;
    }
    auto uri = MakeUri(Id(), connection_string, pool_config_);
    if (!mongoc_uri_get_database(uri.get())) {
        throw InvalidConfigException("MongoDB uri for pool '") << Id() << "' must include database name";
    }
    orig_connection_string_ = connection_string;
    bulk_write_support_.store(BulkWriteSupport::kUnknown, std::memory_order_relaxed);
    LOG_WARNING()
        << "New connection string for " << Id() << " found in secdist, all old sockets will be eventually closed";

    // sync: store uri_ before epoch_
    uri_.Assign(std::move(uri));
    epoch_++;

    TESTPOINT("mongo-new-connection-string", {});
}

void CDriverPoolImpl::Ping() {
    static const char* ping_database = "admin";
    static const auto kPingCommand = formats::bson::MakeDoc("ping", 1);
    static const ReadPrefsPtr kPingReadPrefs(MONGOC_READ_NEAREST);

    tracing::Span span("mongo_ping");
    span.AddTag(tracing::kDatabaseType, tracing::kDatabaseMongoType);
    span.AddTag(tracing::kDatabaseInstance, ping_database);

    // Do not mess with error stats
    auto conn = Acquire();

    MongoError error;
    stats::OperationStopwatch ping_sw(GetStatistics().pool->ping, "ping");
    const bson_t* native_cmd_bson_ptr = kPingCommand.GetBson().get();
    if (!mongoc_client_command_simple(
            conn.get(),
            ping_database,
            native_cmd_bson_ptr,
            kPingReadPrefs.Get(),
            nullptr,
            error.GetNative()
        ))
    {
        ping_sw.AccountError(error.GetKind());
        error.Throw("Ping failed");
    }

    ping_sw.AccountSuccess();
}

CDriverPoolImpl::BoundClientPtr CDriverPoolImpl::Acquire() {
    const stats::ConnectionWaitStopwatch conn_wait_sw(GetStatistics().pool);
    return BoundClientPtr{Pop(), this};
}

CDriverPoolImpl::ConnPtr CDriverPoolImpl::Pop() {
    stats::ConnectionThrottleStopwatch queue_sw(GetStatistics().pool);

    auto queue_deadline = engine::Deadline::FromDuration(queue_timeout_);
    std::optional<engine::Deadline::Duration> inherited_timeout{};

    const auto dynamic_config = GetConfig();
    if (dynamic_config[::dynamic_config::USERVER_DEADLINE_PROPAGATION_ENABLED]) {
        HandleCancellations(queue_deadline, inherited_timeout);
    }

    engine::SemaphoreLock in_use_lock(in_use_semaphore_, queue_deadline);
    if (!in_use_lock) {
        ++GetStatistics().pool->overload;
        throw PoolOverloadException("Mongo pool '"
        ) << Id()
          << "' has reached size limit: " << max_size_.load() << ". " << MakeQueueDeadlineMessage(inherited_timeout);
    }

    auto conn = TryGetIdle();
    if (!conn) {
        const engine::SemaphoreLock connecting_lock(connecting_semaphore_, queue_deadline);

        // retry getting idle connection after the wait
        conn = TryGetIdle();
        if (!conn) {
            if (!connecting_lock) {
                ++GetStatistics().pool->overload;
                throw PoolOverloadException("Mongo pool '"
                ) << Id()
                  << "' has too many establishing connections. " << MakeQueueDeadlineMessage(inherited_timeout);
            }
            engine::SemaphoreLock slot(live_connections_semaphore_, std::defer_lock);
            while (true) {
                auto available = connection_available_.Subscribe();
                conn = TryGetIdle();
                if (conn || slot.TryLock()) {
                    break;
                }
                TESTPOINT("mongo-waiting-for-connection", {});
                const auto status = available.WaitUntil(queue_deadline);
                if (status == engine::FutureStatus::kCancelled) {
                    throw CancelledException("Cancelled while waiting for a Mongo connection");
                }
                if (status == engine::FutureStatus::kTimeout || queue_deadline.IsReached()) {
                    ++GetStatistics().pool->overload;
                    throw PoolOverloadException("Mongo pool '") << Id() << "' has too many connections still closing";
                }
            }
            if (!conn) {
                queue_sw.Stop();
                try {
                    conn = Create(std::move(slot));
                } catch (...) {
                    // Failed creation releases a slot too.
                    connection_available_.Send();
                    throw;
                }
                TESTPOINT("mongo-connection-created", {});
            }
        }
    }

    UASSERT(conn);
    in_use_lock.Release();
    return conn;
}

void CDriverPoolImpl::Push(ConnPtr conn) noexcept {
    UASSERT(conn);
    if (SizeApprox() > MaxSize()) {
        /*
         * We might get many connections, and after that make the max_size lower
         * (e.g. due to congestion control). In this case extra connections must be
         * dropped.
         */
        Drop(std::move(conn));
        UASSERT(!conn);
    } else if (conn->GetEpoch() != epoch_ || conn->IsExpired(max_connection_lifetime_.load())) {
        Drop(std::move(conn));
        UASSERT(!conn);
    }
    if (conn && !queue_.enqueue(std::move(conn))) {
        Drop(std::move(conn));
    }
    in_use_semaphore_.unlock_shared();
    connection_available_.Send();
}

void CDriverPoolImpl::Drop(ConnPtr conn) noexcept {
    if (!conn) {
        return;
    }

    --size_;
    ++GetStatistics().pool->closed;
    // mongoc_client_destroy may wait for endSessions. Do not block pool users.
    auto close = [this, conn = std::move(conn)]() mutable {
        conn.reset();
        connection_available_.Send();
    };
    try {
        TESTPOINT("mongo-before-close-task", {});
        close_tasks_.CriticalAsyncDetach("mongo_close_connection", std::move(close));
    } catch (...) {
        // If launch failed before ownership transfer, close synchronously. Otherwise
        // CriticalAsyncDetach has already cancelled and waited for the owning task.
        close();
    }
}

CDriverPoolImpl::ConnPtr CDriverPoolImpl::TryGetIdle() {
    ConnPtr conn{};
    while (queue_.try_dequeue(conn)) {
        if (conn->GetEpoch() == epoch_.load() && !conn->IsExpired(max_connection_lifetime_.load())) {
            return conn;
        }
        Drop(std::move(conn));
    }
    return nullptr;
}

CDriverPoolImpl::ConnPtr CDriverPoolImpl::Create(engine::SemaphoreLock slot) {
    UASSERT(slot);
    // "admin" is an internal mongodb database and always exists/accessible
    static const char* ping_database = "admin";
    static const auto kPingCommand = formats::bson::MakeDoc("ping", 1);
    static const ReadPrefsPtr kPingReadPrefs(MONGOC_READ_NEAREST);

    LOG_DEBUG() << "Creating mongo connection";

    auto epoch = epoch_.load();  // sync: load epoch_ before uri_
    auto uri = uri_.Read();

    const auto lifetime_factor = GenerateConnectionLifetimeFactor();
    auto client = ClientPtr{mongoc_client_new_from_uri(&**uri)};
    auto conn = std::make_unique<Connection>(std::move(client), &apm_stats_, epoch, std::move(slot), lifetime_factor);

    // Set command monitoring events to get command durations.
    {
        mongoc_apm_callbacks_t* cbs = mongoc_apm_callbacks_new();
        mongoc_apm_set_command_succeeded_cb(cbs, CommandSucceeded);
        mongoc_apm_set_command_failed_cb(cbs, CommandFailed);
        mongoc_apm_set_server_heartbeat_started_cb(cbs, HeartbeatStarted);
        mongoc_apm_set_server_heartbeat_succeeded_cb(cbs, HeartbeatSuccess);
        mongoc_apm_set_server_heartbeat_failed_cb(cbs, HeartbeatFailed);
        mongoc_apm_set_topology_changed_cb(cbs, TopologyChanged);
        mongoc_apm_set_topology_opening_cb(cbs, TopologyOpening);
        mongoc_apm_set_topology_closed_cb(cbs, TopologyClosed);
        BSON_ASSERT(mongoc_client_set_apm_callbacks(conn->GetNativePtr(), cbs, conn->GetStatsPtr()));
        mongoc_apm_callbacks_destroy(cbs);
    }

    mongoc_client_set_error_api(conn->GetNativePtr(), MONGOC_ERROR_API_VERSION_2);
    mongoc_client_set_stream_initiator(conn->GetNativePtr(), &MakeAsyncStream, &init_data_);
#if MONGOC_CHECK_VERSION(1, 26, 0)
    mongoc_client_set_usleep_impl(conn->GetNativePtr(), &MongocCoroFrieldlyUsleep, nullptr);
#else
    LOG_LIMITED_WARNING()
        << "Cannot use coro-friendly usleep in mongo driver, "
           "link against newer mongo-c-driver to fix";
#endif

    if (!app_name_.empty()) {
        mongoc_client_set_appname(conn->GetNativePtr(), app_name_.c_str());
    }

    // force topology refresh
    // XXX: Periodic task forcing topology refresh?
    MongoError error;
    stats::OperationStopwatch ping_sw(GetStatistics().pool->ping, "ping");
    const bson_t* native_cmd_bson_ptr = kPingCommand.GetBson().get();
    if (!mongoc_client_command_simple(
            conn->GetNativePtr(),
            ping_database,
            native_cmd_bson_ptr,
            kPingReadPrefs.Get(),
            nullptr,
            error.GetNative()
        ))
    {
        ping_sw.AccountError(error.GetKind());
        error.Throw("Couldn't create a connection in mongo pool '" + Id() + '\'');
    }

    ++size_;
    ping_sw.AccountSuccess();
    ++GetStatistics().pool->created;
    return conn;
}

void CDriverPoolImpl::DoMaintenance() {
    LOG_DEBUG() << "Starting mongo pool '" << Id() << "' maintenance";
    // Bound this scan by the initial size; size limits below use the current size.
    const auto count = size_.load();
    std::vector<std::pair<engine::SemaphoreLock, ConnPtr>> idle;
    idle.reserve(count);
    const auto enqueue = [&](ConnPtr conn) {
        // On failure, moodycamel leaves ownership in conn.
        if (!queue_.enqueue(std::move(conn))) {
            Drop(std::move(conn));
        }
    };
    // Hold surviving connections until the scan ends to avoid checking them twice.
    for (std::size_t i = 0; i < count; ++i) {
        engine::SemaphoreLock lock(in_use_semaphore_, std::try_to_lock);
        ConnPtr conn;
        if (!queue_.try_dequeue(conn)) {
            break;
        }
        if (conn->GetEpoch() != epoch_.load() || conn->IsExpired(max_connection_lifetime_.load()) ||
            size_.load() > MaxSize())
        {
            Drop(std::move(conn));
        } else if (!lock) {
            enqueue(std::move(conn));
        } else {
            idle.emplace_back(std::move(lock), std::move(conn));
        }
    }
    auto idle_drop_left = kIdleConnectionDropRate;
    for (auto& [lock, conn] : idle) {
        if (idle_drop_left && size_.load() > idle_limit_) {
            --idle_drop_left;
            Drop(std::move(conn));
        } else {
            enqueue(std::move(conn));
        }
    }
    connection_available_.Send();
    LOG_DEBUG() << "Finished mongo pool '" << Id() << "' maintenance";
}

}  // namespace storages::mongo::impl::cdriver

USERVER_NAMESPACE_END
