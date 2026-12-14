#pragma once

#include <cstddef>
#include <optional>
#include <string>

#include <userver/dynamic_config/snapshot.hpp>
#include <userver/formats/json/masking.hpp>
#include <userver/utils/impl/transparent_hash.hpp>

USERVER_NAMESPACE_BEGIN

namespace server::handlers::impl {

struct BodyLoggingConfig final {
    std::optional<std::size_t> limit;
    std::optional<formats::json::MaskingRules> rules;
};

struct HandlerLoggingConfig final {
    BodyLoggingConfig request;
    BodyLoggingConfig response;
};

using HttpServerLogs = utils::impl::TransparentMap<std::string, HandlerLoggingConfig>;

extern const dynamic_config::Key<HttpServerLogs> kHttpServerLogs;

}  // namespace server::handlers::impl

USERVER_NAMESPACE_END
