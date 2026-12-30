#include <chrono>
#include <string>
#include <string_view>

#include <userver/clients/dns/component.hpp>
#include <userver/clients/http/client.hpp>
#include <userver/clients/http/component.hpp>
#include <userver/clients/http/component_list.hpp>
#include <userver/components/component_context.hpp>
#include <userver/components/minimal_server_component_list.hpp>
#include <userver/server/handlers/http_handler_base.hpp>
#include <userver/testsuite/testsuite_support.hpp>
#include <userver/utils/daemon_run.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

class Ping final : public server::handlers::HttpHandlerBase {
public:
    static constexpr std::string_view kName = "handler-ping";

    using HttpHandlerBase::HttpHandlerBase;

    std::string HandleRequestThrow(const server::http::HttpRequest&, server::request::RequestContext&) const override {
        return "ok";
    }
};

class Fetch final : public server::handlers::HttpHandlerBase {
public:
    static constexpr std::string_view kName = "handler-fetch";

    Fetch(const components::ComponentConfig& config, const components::ComponentContext& context)
        : HttpHandlerBase(config, context),
          client_(context.FindComponent<components::HttpClient>().GetHttpClient())
    {}

    std::string HandleRequestThrow(const server::http::HttpRequest&, server::request::RequestContext&) const override {
        auto response = client_.CreateRequest()
                            .get("http://127.0.0.1:8090/ping")
                            .retry(1)
                            .timeout(std::chrono::seconds{2})
                            .perform();
        response->raise_for_status();
        return std::string{response->body_view()};
    }

private:
    clients::http::Client& client_;
};

}  // namespace

USERVER_NAMESPACE_END

int main(int argc, char* argv[]) {
    using namespace USERVER_NAMESPACE;
    const auto component_list = components::MinimalServerComponentList()
                                    .Append<components::TestsuiteSupport>()
                                    .Append<clients::dns::Component>()
                                    .AppendComponentList(clients::http::ComponentList())
                                    .Append<Ping>()
                                    .Append<Fetch>();
    return utils::DaemonMain(argc, argv, component_list);
}
