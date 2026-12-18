#include <ugrpc/server/middlewares/access_log/middleware.hpp>

#include <userver/logging/impl/logger_base.hpp>
#include <userver/logging/level.hpp>
#include <userver/ugrpc/impl/to_string.hpp>
#include <userver/utils/impl/internal_tag.hpp>

#include <ugrpc/server/impl/format_log_message.hpp>

USERVER_NAMESPACE_BEGIN

namespace ugrpc::server::middlewares::access_log {

namespace {

const logging::AccessTskvLogExtra kEmptyExtra;

void WriteAccessLog(
    MiddlewareCallContext& context,
    const std::optional<grpc::Status>& status,
    logging::TextLoggerRef access_tskv_logger,
    const logging::impl::AccessTskvLogExtraRegistry& registry
) noexcept {
    try {
        const auto& server_context = context.GetServerContext();
        constexpr auto kLevel = logging::Level::kInfo;

        if (access_tskv_logger.ShouldLog(kLevel)) {
            auto formatter = impl::FormatLogMessage(
                server_context.client_metadata(),
                server_context.peer(),
                ugrpc::impl::ToStringView(server_context.ExperimentalGetAuthority()),
                context.GetCallAcceptTime(),
                context.GetCallName(),
                status.has_value() ? std::make_optional(status->error_code()) : std::nullopt
            );
            const auto* stored_extra = context.GetStorageContext().GetOptional(kAccessTskvLogExtraTag);
            const auto& extra = stored_extra ? *stored_extra : kEmptyExtra;
            auto& item = formatter.GetTextLogItem();
            item.log_line.append(extra.GetString(utils::impl::InternalTag{}));
            registry.AppendFields(item, extra);
            access_tskv_logger.Log(kLevel, formatter.ExtractTextLogItem());
        }
    } catch (const std::exception& ex) {
        LOG_ERROR() << "Error in WriteAccessLog: " << ex;
    }
}

}  // namespace

Middleware::Middleware(Settings&& settings)
    : logger_(std::move(settings.access_tskv_logger)),
      registry_(settings.access_tskv_registry)
{}

void Middleware::PostCallFinish(MiddlewareCallContext& context, const std::optional<grpc::Status>& status) const {
    WriteAccessLog(context, status, *logger_, registry_);
}

}  // namespace ugrpc::server::middlewares::access_log

USERVER_NAMESPACE_END
