#include <userver/server/server.hpp>

#include <fmt/ranges.h>

#include <atomic>
#include <shared_mutex>
#include <stdexcept>

#include <userver/alerts/source.hpp>
#include <userver/components/statistics_storage.hpp>
#include <userver/logging/log.hpp>
#include <userver/utils/assert.hpp>

#include <engine/ev/thread_pool.hpp>
#include <engine/task/task_processor.hpp>
#include <server/handlers/http_handler_base_statistics.hpp>
#include <server/handlers/http_server_settings.hpp>
#include <server/http/http_request_handler.hpp>
#include <server/net/endpoint_info.hpp>
#include <server/net/listener.hpp>
#include <server/net/stats.hpp>
#include <server/request/response_data_accounter.hpp>
#include <server/requests_view.hpp>
#include <server/server_config.hpp>
#include <userver/dynamic_config/storage/component.hpp>
#include <userver/engine/deadline.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/fs/blocking/read.hpp>
#include <userver/logging/impl/access_tskv_log_extra_registry.hpp>
#include <userver/server/http/http_request.hpp>
#include <userver/server/middlewares/configuration.hpp>
#include <userver/utils/resource_scopes.hpp>
#include <userver/utils/statistics/storage.hpp>

#include <dynamic_config/variables/USERVER_HTTP_SERVER_LOGS.hpp>

USERVER_NAMESPACE_BEGIN

namespace server {

namespace {

const alerts::Source kInvalidRequestPath{"invalid_request_path"};

struct PortInfo final {
    void Init(
        const ServerConfig& config,
        const net::ListenerConfig& listener_config,
        const components::ComponentContext& component_context,
        const logging::impl::AccessTskvLogExtraRegistry& access_tskv_registry,
        bool is_monitor
    );

    void Start();

    void StopListening();

    void WaitForNoConnections(engine::Deadline deadline) const;

    void DestroyListeners();

    void Stop();

    bool IsRunning() const noexcept;

    std::optional<http::HttpRequestHandler> request_handler;
    std::shared_ptr<net::EndpointInfo> endpoint_info;
    request::ResponseDataAccounter data_accounter;
    std::vector<net::Listener> listeners;
};

void PortInfo::Init(
    const ServerConfig& config,
    const net::ListenerConfig& listener_config,
    const components::ComponentContext& component_context,
    const logging::impl::AccessTskvLogExtraRegistry& access_tskv_registry,
    bool is_monitor
) {
    LOG_DEBUG() << "Creating listener" << (is_monitor ? " (monitor)" : "");

    engine::TaskProcessor& task_processor =
        listener_config.task_processor
            ? component_context.GetTaskProcessor(*listener_config.task_processor)
            : engine::current_task::GetTaskProcessor();

    request_handler.emplace(component_context, config, access_tskv_registry, is_monitor);

    endpoint_info = std::make_shared<net::EndpointInfo>(listener_config, *request_handler);

    const auto& event_thread_pool = task_processor.EventThreadPool();
    size_t listener_shards = listener_config.shards ? *listener_config.shards : event_thread_pool.GetSize();

    listeners.reserve(listener_shards);
    while (listener_shards--) {
        listeners.emplace_back(endpoint_info, task_processor, data_accounter);
    }
}

void PortInfo::Start() {
    UASSERT(request_handler);
    for (auto& listener : listeners) {
        listener.Start();
    }
}

void PortInfo::StopListening() {
    LOG_TRACE() << "Stopping listening for new connections";
    for (auto& listener : listeners) {
        listener.StopListening();
    }
    LOG_TRACE() << "Stopped listening for new connections";
}

void PortInfo::WaitForNoConnections(engine::Deadline deadline) const {
    LOG_TRACE() << "Waiting for active connections processing for " << deadline.TimeLeft();
    for (const auto& listener : listeners) {
        if (deadline.IsReached()) {
            break;
        }
        listener.WaitForNoConnections(deadline);
    }
}

void PortInfo::DestroyListeners() {
    LOG_TRACE() << "Stopping listeners and active connections processing";
    listeners.clear();
    LOG_TRACE() << "Stopped listeners and active connections processing";
}

void PortInfo::Stop() {
    DestroyListeners();

    if (endpoint_info) {
        UASSERT_MSG(endpoint_info->connection_count == 0, "Not all the connections were closed");
    }

    LOG_TRACE() << "Stopping request handlers";
    request_handler.reset();
    LOG_TRACE() << "Stopped request handlers";
}

bool PortInfo::IsRunning() const noexcept { return request_handler && request_handler->IsAddHandlerDisabled(); }

void CollectRequestPaths(const PortInfo& info, std::unordered_set<std::string>& paths) {
    if (!info.request_handler) {
        return;
    }
    const auto locker = info.request_handler->GetHandlerInfoIndex().GetHandlers().Lock();
    const auto& handlers = *locker;
    paths.reserve(paths.size() + handlers.size());
    for (const auto& handler : handlers) {
        if (auto* path = std::get_if<std::string>(&handler->GetConfig().path); path) {
            paths.insert(*path);
        }
    }
}

}  // namespace

class ServerImpl final {
public:
    ServerImpl(
        ServerConfig config,
        const storages::secdist::SecdistConfig& secdist,
        const components::ComponentContext& component_context
    );
    ~ServerImpl();

    void StartPortInfo();
    void StartMonitorPortInfo();
    void StopServing(engine::Deadline serving_shutdown_deadline);
    void Stop();

    void AddHandler(const handlers::HttpHandlerBase& handler, engine::TaskProcessor& task_processor);

    std::size_t GetThrottlableHandlersCount() const;
    std::chrono::milliseconds GetAvgRequestTimeMs() const;
    const http::HttpRequestHandler& GetHttpRequestHandler(bool is_monitor) const;
    net::StatsAggregation GetServerStats() const;
    const ServerConfig& GetServerConfig() const { return config_; }

    const logging::impl::AccessTskvLogExtraRegistry& GetAccessTskvLogExtraRegistry() const {
        return access_tskv_registry_;
    }

    const std::vector<std::string>& GetMiddlewares() const;

    RequestsView& GetRequestsView();
    void WriteTotalHandlerStatistics(utils::statistics::Writer& writer) const;

    void SetRpsRatelimitStatusCode(http::HttpStatus status_code);
    void SetRpsRatelimit(std::optional<size_t> rps);
    std::uint64_t GetTotalRequests() const;

private:
    void OnConfigUpdate(const dynamic_config::Snapshot& snapshot);

    // Waits for the code blocks protected by `state_mutex_` that could have missed the latest change of `state_`.
    void WaitForStateReaders();

    enum State : std::uint8_t {
        // The listeners of the main port are not started yet.
        kNotStarted,
        // The listeners accept connections.
        kRunning,
        // StopServing() waits for the active connections, the listeners are alive.
        kStoppingServing,
        // StopServing() destroys the listeners.
        kDestroyingListeners,
        // StopServing() is finished, there are no listeners.
        kStoppedServing,
        // Stop() was called.
        kStopping,
    };

    const logging::impl::AccessTskvLogExtraRegistry access_tskv_registry_;

    PortInfo main_port_info_;
    PortInfo monitor_port_info_;

    std::atomic<size_t> throttlable_handlers_count_{0};

    mutable std::shared_mutex state_mutex_;
    std::atomic<State> state_{State::kNotStarted};

    std::atomic<bool> has_requests_view_watchers_{false};
    RequestsView requests_view_{};

    ServerConfig config_;
    std::vector<std::string> middlewares_;

    std::unordered_set<std::string> available_paths_{};
    dynamic_config::Source dynamic_config_;
    utils::statistics::MetricsStoragePtr metrics_storage_;
    utils::ResourceScopeStorage& scopes_;
};

ServerImpl::ServerImpl(
    ServerConfig config,
    const storages::secdist::SecdistConfig& secdist,
    const components::ComponentContext& component_context
)
    : access_tskv_registry_(config.logger_access_tskv_extra_fields),
      config_(std::move(config)),
      dynamic_config_(component_context.FindComponent<components::DynamicConfig>().GetSource()),
      metrics_storage_(component_context.FindComponent<components::StatisticsStorage>().GetMetricsStorage()),
      scopes_(component_context.Scopes())
{
    LOG_DEBUG() << "Creating server";

    for (auto& port : config_.listener.ports) {
        port.ReadTlsSettings(secdist);
        port.InitSslCtx();

        if (port.ssl_ctx) {
            port.ssl_ctx->SetHttpVersion(config_.listener.connection_config.http_version);
        }
    }
    main_port_info_.Init(config_, config_.listener, component_context, access_tskv_registry_, false);
    if (config_.max_response_size_in_flight) {
        main_port_info_.data_accounter.SetMaxPendingResponsesSizeInBytes(*config_.max_response_size_in_flight);
    }
    if (config_.monitor_listener) {
        monitor_port_info_.Init(config_, *config_.monitor_listener, component_context, access_tskv_registry_, true);
    }

    middlewares_ =
        component_context.FindComponent<middlewares::PipelineBuilder>(config_.middleware_pipeline_builder)
            .BuildPipeline(middlewares::DefaultPipeline());

    LOG_INFO() << "Server is created, listening for incoming connections.";
}

ServerImpl::~ServerImpl() { Stop(); }

void ServerImpl::StartPortInfo() {
    UASSERT(main_port_info_.request_handler);

    if (has_requests_view_watchers_.load()) {
        auto queue = requests_view_.GetQueue();
        requests_view_.StartBackgroundWorker();
        auto hook = [queue](std::shared_ptr<http::HttpRequest> request) mutable { queue->enqueue(std::move(request)); };
        main_port_info_.request_handler->SetNewRequestHook(hook);
    }

    main_port_info_.request_handler->DisableAddHandler();
    main_port_info_.Start();
    if (state_.exchange(State::kRunning) != State::kNotStarted) {
        utils::AbortWithStacktrace("The server should be started at most once and before it is stopped");
    }

    if (monitor_port_info_.request_handler) {
        monitor_port_info_.request_handler->DisableAddHandler();
    }

    CollectRequestPaths(main_port_info_, available_paths_);
    CollectRequestPaths(monitor_port_info_, available_paths_);

    dynamic_config_.UpdateAndListen(
        scopes_,
        this,
        "Validate USERVER_HTTP_SERVER_LOGS",
        &ServerImpl::OnConfigUpdate,
        ::dynamic_config::USERVER_HTTP_SERVER_LOGS
    );
}

void ServerImpl::StartMonitorPortInfo() {
    if (monitor_port_info_.request_handler) {
        monitor_port_info_.Start();
    } else {
        LOG_WARNING() << "No 'listener-monitor' in 'server' component";
    }
}

void ServerImpl::StopServing(engine::Deadline serving_shutdown_deadline) {
    if (state_.exchange(State::kStoppingServing) != State::kRunning) {
        utils::AbortWithStacktrace("StopServing() should be called at most once and only in the Running state");
    }

    LOG_INFO() << "Stopping listening";
    main_port_info_.StopListening();
    monitor_port_info_.StopListening();
    LOG_INFO() << "Stopped listening";

    LOG_INFO() << "Stopping servering";
    main_port_info_.WaitForNoConnections(serving_shutdown_deadline);
    monitor_port_info_.WaitForNoConnections(serving_shutdown_deadline);

    if (state_.exchange(State::kDestroyingListeners) != State::kStoppingServing) {
        utils::AbortWithStacktrace("No state transitions (like Stop()) should happen during StopServing() execution");
    }
    WaitForStateReaders();

    main_port_info_.DestroyListeners();
    monitor_port_info_.DestroyListeners();

    if (state_.exchange(State::kStoppedServing) != State::kDestroyingListeners) {
        utils::AbortWithStacktrace("No state transitions (like Stop()) should happen during StopServing() execution");
    }
    LOG_INFO() << "Stopped serving";
}

void ServerImpl::WaitForStateReaders() { const std::unique_lock lock{state_mutex_}; }

void ServerImpl::Stop() {
    const auto previous_state = state_.exchange(State::kStopping);
    switch (previous_state) {
        case State::kStopping:
            return;
        case State::kNotStarted:
        case State::kRunning:
        case State::kStoppedServing:
            break;
        case State::kStoppingServing:
        case State::kDestroyingListeners:
            utils::AbortWithStacktrace("Stop() should not be called during StopServing() execution");
    }

    WaitForStateReaders();

    LOG_INFO() << "Stopping server";
    main_port_info_.Stop();
    monitor_port_info_.Stop();
    LOG_INFO() << "Stopped server";
}

void ServerImpl::AddHandler(const handlers::HttpHandlerBase& handler, engine::TaskProcessor& task_processor) {
    UASSERT(!main_port_info_.IsRunning());

    if (handler.IsMonitor() && !monitor_port_info_.request_handler) {
        throw std::logic_error(
            "Attempt to register a handler for 'listener-monitor' that was not "
            "configured in 'server' section of the component config"
        );
    }

    if (handler.IsMonitor()) {
        UINVARIANT(
            monitor_port_info_.request_handler,
            "Attempt to register monitor handler while the server has no "
            "'listener-monitor'"
        );
        monitor_port_info_.request_handler->AddHandler(handler, task_processor);
    } else {
        UASSERT(main_port_info_.request_handler);
        main_port_info_.request_handler->AddHandler(handler, task_processor);
    }

    if (!handler.IsMonitor()) {
        if (handler.GetConfig().throttling_enabled) {
            throttlable_handlers_count_++;
        }
    }
}

std::size_t ServerImpl::GetThrottlableHandlersCount() const {
    UASSERT(main_port_info_.IsRunning());
    return throttlable_handlers_count_.load();
}

std::chrono::milliseconds ServerImpl::GetAvgRequestTimeMs() const {
    return main_port_info_.data_accounter.GetAvgRequestTime();
}

const http::HttpRequestHandler& ServerImpl::GetHttpRequestHandler(bool is_monitor) const {
    if (is_monitor) {
        UASSERT(monitor_port_info_.request_handler);
        return *monitor_port_info_.request_handler;
    }

    UASSERT(main_port_info_.request_handler);
    return *main_port_info_.request_handler;
}

net::StatsAggregation ServerImpl::GetServerStats() const {
    net::StatsAggregation summary;

    const std::shared_lock lock{state_mutex_};
    const auto state = state_.load();
    if (state != State::kRunning && state != State::kStoppingServing) {
        // The listeners are not started yet, are being destroyed or are already destroyed
        return summary;
    }
    for (const auto& listener : main_port_info_.listeners) {
        summary += listener.GetStats();
    }

    return summary;
}

const std::vector<std::string>& ServerImpl::GetMiddlewares() const { return middlewares_; }

RequestsView& ServerImpl::GetRequestsView() {
    UASSERT(!main_port_info_.IsRunning() || has_requests_view_watchers_.load());

    has_requests_view_watchers_.store(true);
    return requests_view_;
}

void ServerImpl::WriteTotalHandlerStatistics(utils::statistics::Writer& writer) const {
    handlers::HttpHandlerStatisticsSnapshot total;

    {
        // Protect against main_port_info_.request_handler_.reset() in Stop()
        const std::shared_lock lock{state_mutex_};
        if (state_ == State::kStopping) {
            return;
        }

        UASSERT(main_port_info_.request_handler);
        const auto& handlers = main_port_info_.request_handler->GetHandlerInfoIndex().GetHandlers().Lock();

        for (const auto& handler_ptr : *handlers) {
            for (const auto method : handler_ptr->GetAllowedMethods()) {
                total.Add(handlers::HttpHandlerStatisticsSnapshot{
                    handler_ptr->GetHandlerStatistics().GetOverallStatistics().GetByMethod(method)
                });
            }
        }
    }

    writer = total;
}

void ServerImpl::SetRpsRatelimitStatusCode(http::HttpStatus status_code) {
    UASSERT(main_port_info_.request_handler);
    main_port_info_.request_handler->SetRpsRatelimitStatusCode(status_code);
}

void ServerImpl::SetRpsRatelimit(std::optional<size_t> rps) {
    UASSERT(main_port_info_.request_handler);
    main_port_info_.request_handler->SetRpsRatelimit(rps);
}

std::uint64_t ServerImpl::GetTotalRequests() const {
    const auto stats = GetServerStats();
    return stats.active_request_count + stats.requests_processed_count.value;
}

Server::Server(
    ServerConfig config,
    const storages::secdist::SecdistConfig& secdist,
    const components::ComponentContext& component_context
)
    : pimpl_(std::make_unique<ServerImpl>(std::move(config), secdist, component_context))
{}

Server::~Server() = default;

const ServerConfig& Server::GetConfig() const { return pimpl_->GetServerConfig(); }

logging::AccessTskvLogKey Server::GetAccessTskvLogKey(std::string_view name) const {
    return pimpl_->GetAccessTskvLogExtraRegistry().GetFieldKey(name);
}

std::vector<std::string> Server::GetCommonMiddlewares() const { return pimpl_->GetMiddlewares(); }

std::vector<std::string> Server::GetCommonMiddlewares(bool) const { return GetCommonMiddlewares(); }

bool Server::GetResponseHostnameDefault(bool) const { return GetConfig().set_response_server_hostname; }

void Server::WriteMonitorData(utils::statistics::Writer& writer) const {
    const auto server_stats = pimpl_->GetServerStats();
    if (auto conn_stats = writer["connections"]) {
        conn_stats["active"] = server_stats.active_connections;
        conn_stats["opened"]["v2"] = server_stats.connections_created;
        conn_stats["closed"]["v2"] = server_stats.connections_closed;
    }

    if (auto request_stats = writer["requests"]) {
        request_stats["active"] = server_stats.active_request_count;
        request_stats["avg-lifetime-ms"] = pimpl_->GetAvgRequestTimeMs().count();
        request_stats["processed"]["v2"] = server_stats.requests_processed_count;
        request_stats["parsing"] = server_stats.parser_stats.parsing_request_count;

        if (auto http2_request_stats = request_stats["http2"]) {
            http2_request_stats["streams-count"] = server_stats.parser_stats.streams_count;
            http2_request_stats["streams-parse-error"] = server_stats.parser_stats.streams_parse_error;
            http2_request_stats["streams-close"] = server_stats.parser_stats.streams_close;
            http2_request_stats["reset-streams"] = server_stats.parser_stats.reset_streams;
            http2_request_stats["goaway"] = server_stats.parser_stats.goaway;
        }
    }
}

void Server::WriteTotalHandlerStatistics(utils::statistics::Writer& writer) const {
    pimpl_->WriteTotalHandlerStatistics(writer);
}

net::StatsAggregation Server::GetServerStats() const { return pimpl_->GetServerStats(); }

void Server::AddHandler(const handlers::HttpHandlerBase& handler, engine::TaskProcessor& task_processor) {
    pimpl_->AddHandler(handler, task_processor);
}

const http::HttpRequestHandler& Server::GetHttpRequestHandler(bool is_monitor) const {
    return pimpl_->GetHttpRequestHandler(is_monitor);
}

void Server::StartMonitorPort()
{
    LOG_INFO() << "Starting monitor port";
    pimpl_->StartMonitorPortInfo();
    LOG_INFO() << "Monitor port is started";
}

void Server::Start() {
    LOG_INFO() << "Starting server port";
    pimpl_->StartPortInfo();
    LOG_INFO() << "Server port is started";
}

void Server::StopServing(engine::Deadline serving_shutdown_deadline) { pimpl_->StopServing(serving_shutdown_deadline); }

void Server::Stop() { pimpl_->Stop(); }

RequestsView& Server::GetRequestsView() { return pimpl_->GetRequestsView(); }

void Server::SetLimit(std::optional<size_t> new_limit) { SetRpsRatelimit(new_limit); }

size_t Server::GetLimitableHandlersCount() const { return pimpl_->GetThrottlableHandlersCount(); }

void Server::SetRpsRatelimit(std::optional<size_t> rps) { pimpl_->SetRpsRatelimit(rps); }

void Server::SetRpsRatelimitStatusCode(http::HttpStatus status_code) { pimpl_->SetRpsRatelimitStatusCode(status_code); }

std::uint64_t Server::GetTotalRequests() const { return pimpl_->GetTotalRequests(); }

void Server::WriteMetrics(utils::statistics::Writer& writer) const {
    if (auto server = writer["server"]) {
        WriteMonitorData(server);
    }

    if (auto handler_total = writer["http.handler.total"]) {
        WriteTotalHandlerStatistics(handler_total);
    }
}

void ServerImpl::OnConfigUpdate(const dynamic_config::Snapshot& snapshot) {
    const auto& config = snapshot[::dynamic_config::USERVER_HTTP_SERVER_LOGS];
    std::vector<std::string_view> missing_paths{};
    for (const auto& [key, _] : config.extra) {
        if (key.starts_with('/') && available_paths_.count(key) == 0) {
            missing_paths.emplace_back(key);
        }
    }
    if (missing_paths.empty()) {
        kInvalidRequestPath.StopAlertNow(*metrics_storage_);
    } else {
        kInvalidRequestPath.FireAlert(*metrics_storage_, alerts::Source::kInfiniteDuration);
        LOG_WARNING(
            "Typo in USERVER_HTTP_SERVER_LOGS: there aren't handlers in a server: [{}].",
            fmt::join(missing_paths, ", ")
        );
    }
}

const alerts::Source& handlers::GetInvalidRequestPathAlert() { return kInvalidRequestPath; }

}  // namespace server

USERVER_NAMESPACE_END
