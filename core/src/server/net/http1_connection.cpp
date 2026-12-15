#include <server/net/http1_connection.hpp>

#include <array>
#include <system_error>
#include <vector>

#include <server/http/http_response_impl.hpp>
#include <server/http/request_handler_base.hpp>

#include <userver/engine/async.hpp>
#include <userver/engine/exception.hpp>
#include <userver/engine/io/exception.hpp>
#include <userver/engine/io/tls_wrapper.hpp>
#include <userver/engine/task/cancel.hpp>
#include <userver/engine/wait_any.hpp>
#include <userver/logging/log.hpp>
#include <userver/server/request/request_config.hpp>
#include <userver/server/request/request_context.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/fast_scope_guard.hpp>
#include <userver/utils/impl/internal_tag.hpp>

USERVER_NAMESPACE_BEGIN

namespace server::net {

Http1Connection::Http1Connection(
    const ConnectionConfig& config,
    const request::HttpRequestConfig& handler_defaults_config,
    std::unique_ptr<engine::io::RwBase> peer_socket,
    const engine::io::Sockaddr& remote_address,
    const engine::io::Sockaddr& local_address,
    const http::RequestHandlerBase& request_handler,
    Stats& stats,
    request::ResponseDataAccounter& data_accounter
)
    : ConnectionBase(std::move(peer_socket), remote_address.PrimaryAddressString(), config, request_handler, stats),
      config_(config),
      handler_defaults_config_(handler_defaults_config),
      request_handler_(request_handler),
      stats_(stats),
      data_accounter_(data_accounter),
      remote_address_(remote_address),
      local_address_(local_address)
{
    LOG_DEBUG() << "Incoming connection from " << GetPeerName() << ", fd " << GetFd();

    ++stats_.active_connections;
    ++stats_.connections_created;
}

void Http1Connection::Process() {
    LOG_TRACE() << "Starting socket listener for fd " << GetFd();

    ListenForRequests();

    Shutdown();
}

void Http1Connection::ListenForRequests() noexcept {
    using RequestBasePtr = std::shared_ptr<http::HttpRequest>;

    try {
        std::vector<RequestBasePtr> pending_requests;

        http::HttpRequestParser request_parser(
            request_handler_.GetHandlerInfoIndex(),
            handler_defaults_config_,
            [&pending_requests](RequestBasePtr&& request_ptr) { pending_requests.push_back(std::move(request_ptr)); },
            stats_.parser_stats,
            data_accounter_,
            remote_address_,
            local_address_
        );

        while (TryParseRequests(request_parser)) {
            for (auto&& request : pending_requests) {
                ProcessRequest(std::move(request));
            }
            pending_requests.clear();
        }
    } catch (const std::exception& ex) {
        LOG_ERROR() << "Error while receiving from peer " << GetPeerName() << " on fd " << GetFd() << ": " << ex;
    }
}

void Http1Connection::ProcessRequest(std::shared_ptr<http::HttpRequest>&& request_ptr) {
    if (request_ptr->IsFinal()) {
        StopAcceptingRequests();
    }

    stats_.active_request_count.Add(1);

    // Keep handler data until the request task and any WebSocket callback have finished.
    const utils::FastScopeGuard reset_handler_data{[&request_ptr]() noexcept {
        request_ptr->GetContext(utils::impl::InternalTag{}).ResetHandlerData(utils::impl::InternalTag{});
    }};

    {
        auto task = HandleQueueItem(request_ptr);
        SendResponse(*request_ptr);

        // awaiting request task finish is necessary in case of streamed
        // response to become sure all access log extra fields are written by
        // middlewares and handler
    }

    request_ptr->WriteAccessLogs(
        request_handler_.LoggerAccess(),
        request_handler_.LoggerAccessTskv(),
        GetPeerName(),
        request_handler_.GetAccessTskvLogExtraRegistry()
    );

    if (request_ptr->IsUpgradeWebsocket()) {
        request_ptr->DoUpgrade(ExtractSocket(), std::move(remote_address_));
        StopAcceptingRequests();
    }
}

void Http1Connection::SendResponse(http::HttpRequest& request) {
    auto& response = http::GetHttpResponseImpl(request);
    UASSERT(!response.IsSent());
    if (IsResponseChainValid() && IsValid()) {
        try {
            // Might be a stream reading or a fully constructed response
            response.SendResponse(GetSocket());
        } catch (const engine::io::IoSystemError& ex) {
            auto log_level = ex.Code().value() == EPIPE ? logging::Level::kWarning : logging::Level::kError;
            LOG(log_level) << "I/O error while sending data: " << ex << response.GetTracingContext().GetLogExtra();
            response.SetSendFailed();
        } catch (const std::exception& ex) {
            LOG_ERROR() << "Error while sending data: " << ex << response.GetTracingContext().GetLogExtra();
            response.SetSendFailed();
        }
    } else {
        response.SetSendFailed();
    }
    stats_.active_request_count.Subtract(1);
    ++stats_.requests_processed_count;
}

}  // namespace server::net

USERVER_NAMESPACE_END
