#include <userver/clients/http/client_with_middlewares.hpp>

#include <userver/utils/impl/internal_tag.hpp>

USERVER_NAMESPACE_BEGIN

namespace clients::http {

ClientWithMiddlewares::ClientWithMiddlewares(
    utils::impl::InternalTag,
    std::shared_ptr<Client> client,
    std::vector<utils::NotNull<clients::http::MiddlewareBase*>> middlewares,
    utils::Flags<ClientOptions> options
)
    : client_(std::move(client)),
      middlewares_(std::move(middlewares)),
      options_(options)
{}

ClientWithMiddlewares::~ClientWithMiddlewares() { wts_.WaitForAllTokens(); }

Request ClientWithMiddlewares::CreateRequest() {
    auto request = client_->CreateRequest();
    request.SetUrlUserinfoAllowed(static_cast<bool>(options_ & ClientOptions::kAllowUserInfo));
    request.SetMiddlewaresList(middlewares_);
    request.SetWaitToken(utils::impl::InternalTag{}, wts_.GetToken());
    return request;
}

}  // namespace clients::http

USERVER_NAMESPACE_END
