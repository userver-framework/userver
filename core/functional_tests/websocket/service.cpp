#include <stdexcept>
#include <string_view>

#include <userver/clients/dns/component.hpp>
#include <userver/testsuite/testsuite_support.hpp>

#include <userver/clients/http/component_list.hpp>
#include <userver/components/minimal_server_component_list.hpp>
#include <userver/concurrent/queue.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/server/handlers/tests_control.hpp>
#include <userver/server/handlers/websocket_handler.hpp>
#include <userver/server/middlewares/http_middleware_base.hpp>
#include <userver/server/request/request_context.hpp>
#include <userver/utils/async.hpp>
#include <userver/utils/daemon_run.hpp>

#include <userver/utest/using_namespace_userver.hpp>

struct HandshakeData {
    std::string origin;
};

const utils::AnyStorageDataTag<server::request::StorageContext, HandshakeData> kHandshakeData;

class HandshakeOriginMiddleware final : public server::middlewares::HttpMiddlewareBase {
public:
    static constexpr std::string_view kName = "handshake-origin-middleware";

    explicit HandshakeOriginMiddleware(const server::handlers::HttpHandlerBase&) {}

private:
    void HandleRequest(server::http::HttpRequest& request, server::request::RequestContext& context) const override {
        Next(request, context);
        if (auto* data = context.GetDataOptional(kHandshakeData); data && !data->origin.empty()) {
            data->origin += "/after-next";
        }
    }
};

class WebsocketsHandler final : public server::handlers::WebsocketHandlerBase {
public:
    static constexpr std::string_view kName = "websocket-handler";

    using WebsocketHandlerBase::WebsocketHandlerBase;

    bool HandleHandshake(server::http::HttpRequest& request, server::request::RequestContext& context) const override {
        static_cast<void>(context.GetInitialDynamicConfig());
        context.EmplaceData(kHandshakeData, request.GetHeader("Origin"));
        return true;
    }

    void Handle(websocket::WebSocketConnection& chat, server::request::RequestContext& context) const override {
        const auto& origin = context.GetData(kHandshakeData).origin;
        if (!origin.empty()) {
            chat.Send({origin, {}, true});
        }

        websocket::Message message;
        while (!engine::current_task::ShouldCancel()) {
            chat.Recv(message);

            if (message.close_status) {
                break;
            }

            if (message.data == "close") {
                chat.Close(websocket::CloseStatus::kGoingAway);
                break;
            }

            if (message.data == "check-initial-dynamic-config") {
                try {
                    static_cast<void>(context.GetInitialDynamicConfig());
                    chat.Send({"invalid", {}, true});
                } catch (const std::logic_error&) {
                    chat.Send({"ok", {}, true});
                }
                continue;
            }

            chat.Send(message);
        }
        if (message.close_status) {
            chat.Close(*message.close_status);
        }
    }

    std::string HandleNonWebsocketRequest(server::http::HttpRequest& request, server::request::RequestContext&)
        const override {
        request.GetHttpResponse().SetStatus(server::http::HttpStatus::kBadRequest);
        return "Not a websocket request";
    }
};

class WebsocketsHandlerAlt final : public server::handlers::WebsocketHandlerBase {
public:
    static constexpr std::string_view kName = "websocket-handler-alt";

    using WebsocketHandlerBase::WebsocketHandlerBase;

    void Handle(websocket::WebSocketConnection& chat, server::request::RequestContext&) const override {
        websocket::Message message;
        while (!engine::current_task::ShouldCancel()) {
            const bool msg_is_received = chat.TryRecv(message);
            if (msg_is_received) {
                if (message.close_status) {
                    break;
                }
                chat.Send(message);
            } else {
                // we could've sent yet another server::websocket::Message
                // e.g. chat.SendBinary(server::websocket::Message{ "blah", {}, true });
            }
        }
        if (message.close_status) {
            chat.Close(*message.close_status);
        }
    }
};

class WebsocketsFullDuplexHandler final : public server::handlers::WebsocketHandlerBase {
public:
    static constexpr std::string_view kName = "websocket-duplex-handler";

    using WebsocketHandlerBase::WebsocketHandlerBase;

    void Handle(websocket::WebSocketConnection& chat, server::request::RequestContext&) const override {
        // Some sync data
        auto queue = concurrent::SpscQueue<std::string>::Create();

        auto reader = utils::Async("reader", [&chat, producer = queue->GetProducer()] {
            websocket::Message message;
            while (!engine::current_task::ShouldCancel()) {
                chat.Recv(message);
                if (message.close_status) {
                    break;
                }
                [[maybe_unused]] auto ret = producer.Push(std::move(message.data));
            }
        });

        auto writer = utils::Async("writer", [&chat, consumer = queue->GetConsumer()] {
            while (!engine::current_task::ShouldCancel()) {
                std::string msg;
                if (!consumer.Pop(msg)) {
                    break;
                }
                chat.SendBinary(msg);
            }
        });

        queue.reset();

        reader.Get();
        writer.Get();
    }
};

class WebsocketsPingPongHandler final : public server::handlers::WebsocketHandlerBase {
public:
    static constexpr std::string_view kName = "websocket-ping-pong-handler";

    using WebsocketHandlerBase::WebsocketHandlerBase;

    void Handle(websocket::WebSocketConnection& chat, server::request::RequestContext&) const override {
        std::chrono::milliseconds time_without_sends{0};
        while (!engine::current_task::ShouldCancel()) {
            if (chat.NotAnsweredSequentialPingsCount() > 3) {
                LOG_WARNING() << "Ping not answered, closing connection";
                chat.Close(websocket::CloseStatus::kGoingAway);
                break;
            }

            chat.SendPing();
            time_without_sends += std::chrono::milliseconds(200);
            engine::InterruptibleSleepFor(std::chrono::milliseconds(200));
        }
    }
};

/// Only configured by the HTTP/2.0 variant of this service, to check what an extended
/// CONNECT of RFC 8441 aimed at an ordinary handler answers.
class PlainHandler final : public server::handlers::HttpHandlerBase {
public:
    static constexpr std::string_view kName = "plain-handler";

    using HttpHandlerBase::HttpHandlerBase;

    std::string HandleRequestThrow(const server::http::HttpRequest&, server::request::RequestContext&) const override {
        return "Not a websocket handler";
    }
};

int main(int argc, char* argv[]) {
    const auto component_list =
        components::MinimalServerComponentList()
            .Append<server::middlewares::SimpleHttpMiddlewareFactory<HandshakeOriginMiddleware>>()
            .Append<WebsocketsHandler>()
            .Append<PlainHandler>()
            .Append<WebsocketsHandlerAlt>()
            .Append<WebsocketsFullDuplexHandler>()
            .Append<WebsocketsPingPongHandler>()
            .Append<clients::dns::Component>()
            .AppendComponentList(clients::http::ComponentList())
            .Append<components::TestsuiteSupport>()
            .Append<server::handlers::TestsControl>();
    return utils::DaemonMain(argc, argv, component_list);
}
