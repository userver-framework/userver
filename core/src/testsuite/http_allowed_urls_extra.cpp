#include <userver/testsuite/http_allowed_urls_extra.hpp>

#include <utility>

#include <userver/rcu/rcu.hpp>

USERVER_NAMESPACE_BEGIN

namespace testsuite {

struct HttpAllowedUrlsExtra::Impl {
    rcu::Variable<std::vector<std::string>> urls;
};

HttpAllowedUrlsExtra::HttpAllowedUrlsExtra() = default;

HttpAllowedUrlsExtra::~HttpAllowedUrlsExtra() = default;

void HttpAllowedUrlsExtra::SetAllowedUrlsExtra(std::vector<std::string>&& urls) { impl_->urls.Assign(std::move(urls)); }

std::vector<std::string> HttpAllowedUrlsExtra::GetAllowedUrlsExtra() const { return impl_->urls.ReadCopy(); }

}  // namespace testsuite

USERVER_NAMESPACE_END
