#pragma once

/// @file userver/ugrpc/server/server.hpp
/// @brief @copybrief ugrpc::server::Server

#include <functional>
#include <memory>
#include <unordered_map>

#include <grpcpp/completion_queue.h>
#include <grpcpp/server_builder.h>

#include <userver/dynamic_config/source.hpp>
#include <userver/engine/task/task_processor_fwd.hpp>
#include <userver/logging/level.hpp>
#include <userver/server/congestion_control/sensor.hpp>
#include <userver/utils/function_ref.hpp>
#include <userver/utils/impl/internal_tag_fwd.hpp>
#include <userver/utils/resource_scopes_fwd.hpp>
#include <userver/utils/statistics/fwd.hpp>
#include <userver/yaml_config/fwd.hpp>

#include <userver/ugrpc/impl/statistics.hpp>
#include <userver/ugrpc/server/middlewares/fwd.hpp>
#include <userver/ugrpc/server/service_base.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::impl {
class CompletionQueuePoolBase;
}  // namespace ugrpc::impl

namespace ugrpc::server {

class GenericServiceBase;

struct TlsConfig {
    // Certificate Authority, for client auth
    std::optional<std::string> ca;

    // Server certificate private key
    std::optional<std::string> key;

    // Server certificate
    std::optional<std::string> cert;
};

/// Settings of the userver-based gRPC EventEngine of a server.
struct EventEngineConfig final {
    /// @brief Use the userver-based gRPC EventEngine for the server.
    ///
    /// The server's socket I/O and timers then run on a userver task processor instead of gRPC's own threads.
    /// Requires @ref ugrpc::server::ServerConfig::use_callback_api. Enabling it changes gRPC settings for
    /// the whole process, see @ref scripts/docs/en/userver/grpc/grpc.md. Such a server must be created,
    /// stopped and destroyed in a coroutine.
    /// Disabled by default.
    bool enabled{false};

    /// @brief Task processor for the EventEngine enabled by @ref ugrpc::server::EventEngineConfig::enabled.
    ///
    /// If null, the task processor that constructs the server is used. The task processor must outlive
    /// the server.
    engine::TaskProcessor* task_processor{nullptr};
};

/// Settings relating to the whole gRPC server
struct ServerConfig final {
    /// The port to listen to. If `0`, a free port will be picked automatically.
    /// If none, the ports have to be configured programmatically using
    /// Server::WithServerBuilder.
    std::optional<int> port{0};

    /// Absolute path to the unix socket to listen to.
    /// A server can listen to both port and unix socket simultaneously.
    std::optional<std::string> unix_socket_path{std::nullopt};

    /// Use gRPC callback/reactor API for accepting RPCs.
    bool use_callback_api{false};

    /// Number of completion queues to create. Should be ~2 times less than number
    /// of worker threads for best RPS.
    std::size_t completion_queue_num{2};

    /// Optional grpc-core channel args
    /// @see https://grpc.github.io/grpc/core/group__grpc__arg__keys.html
    std::unordered_map<std::string, std::string> channel_args{};

    /// The logging level override for the internal grpcpp library. Must be either
    /// `kDebug`, `kInfo` or `kError`.
    logging::Level native_log_level{logging::Level::kError};

    /// Serve a web page with runtime info about gRPC connections
    bool enable_channelz{false};

    /// TLS settings
    TlsConfig tls{};

    /// Whether to apply OpenTelemetry trace-sampling to incoming gRPC requests.
    bool otel_trace_sampling_enabled{false};

    /// userver EventEngine settings.
    EventEngineConfig event_engine{};
};

/// @brief Manages the gRPC server
///
/// All methods are thread-safe.
/// Usually retrieved from ugrpc::server::ServerComponent.
class Server final : public USERVER_NAMESPACE::server::congestion_control::RequestsSource {
public:
    using SetupHook = utils::function_ref<void(grpc::ServerBuilder&)>;

    /// @brief Start building the server
    /// @param scope_storage see @ref resource_scopes_parameter "where to obtain scopes for an object".
    /// @param config gRPC server settings.
    /// @param statistics_storage storage for the server metrics.
    explicit Server(
        utils::ResourceScopeStorage& scope_storage,
        ServerConfig&& config,
        utils::statistics::Storage& statistics_storage
    );

    Server(Server&&) = delete;
    Server& operator=(Server&&) = delete;
    ~Server() override;

    /// @brief Register a service implementation in the server. The user or the
    /// component is responsible for keeping `service` and `middlewares` alive at
    /// least until `Stop` is called.
    void AddService(ServiceBase& service, ServiceConfig&& config);

    /// @overload
    void AddService(GenericServiceBase& service, ServiceConfig&& config);

    /// @brief Get names of all registered services
    std::vector<std::string_view> GetServiceNames() const;

    /// @brief For advanced configuration of the gRPC server
    /// @note The ServerBuilder must not be stored and used outside of `setup`.
    void WithServerBuilder(SetupHook setup);

    /// @brief Start accepting requests
    /// @note Must be called at most once after all the services are registered
    void Start();

    /// @returns The port assigned using `AddListeningPort`
    /// @note Only available after 'Start' has returned
    int GetPort() const noexcept;

    /// @brief Stop accepting requests. Also destroys server statistics and closes
    /// the associated CompletionQueue.
    /// @note Should be called at least once before the services are destroyed
    void Stop() noexcept;

    /// Same as Stop, but:
    /// - does not destroy server statistics
    /// - does not close the associated CompletionQueue
    /// Stop must still be called. StopServing is also useful for testing.
    void StopServing(std::optional<engine::Deadline> serving_shutdown_deadline = std::nullopt) noexcept;

    /// @cond
    // For internal use only.
    std::uint64_t GetTotalRequests() const override;

    // For internal use only.
    ugrpc::impl::CompletionQueuePoolBase* GetCompletionQueues(utils::impl::InternalTag);
    /// @endcond

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace ugrpc::server

USERVER_NAMESPACE_END
