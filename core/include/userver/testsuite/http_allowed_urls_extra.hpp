#pragma once

/// @file userver/testsuite/http_allowed_urls_extra.hpp
/// @brief @copybrief testsuite::HttpAllowedUrlsExtra

#include <string>
#include <vector>

#include <userver/utils/fast_pimpl.hpp>

USERVER_NAMESPACE_BEGIN

namespace testsuite {

/// @brief Testsuite extra allowed HTTP client URLs
class HttpAllowedUrlsExtra final {
public:
    HttpAllowedUrlsExtra();
    HttpAllowedUrlsExtra(const HttpAllowedUrlsExtra&) = delete;
    HttpAllowedUrlsExtra& operator=(const HttpAllowedUrlsExtra&) = delete;
    ~HttpAllowedUrlsExtra();

    void SetAllowedUrlsExtra(std::vector<std::string>&& urls);

    /// @cond
    // Returns a snapshot of the extra URL prefixes for a new request.
    // For internal use only.
    std::vector<std::string> GetAllowedUrlsExtra() const;
    /// @endcond

private:
    struct Impl;
    utils::FastPimpl<Impl, 136, 8> impl_;
};

}  // namespace testsuite

USERVER_NAMESPACE_END
