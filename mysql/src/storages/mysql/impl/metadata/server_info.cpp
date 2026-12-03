#include <storages/mysql/impl/metadata/server_info.hpp>

#include <string_view>

#include <userver/utils/text_light.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::mysql::impl::metadata {

namespace {

ServerInfo::Type ParseServerType(std::string_view server_type_str) {
    using Type = ServerInfo::Type;
    const auto contains = [server_type_str](std::string_view name) {
        for (auto suffix = server_type_str; suffix.size() >= name.size(); suffix.remove_prefix(1)) {
            if (utils::text::ICaseStartsWith(suffix, name)) {
                return true;
            }
        }
        return false;
    };
    if (contains("mysql")) {
        return Type::kMySQL;
    }
    if (contains("mariadb")) {
        return Type::kMariaDB;
    }

    return Type::kUnknown;
}

}  // namespace

ServerInfo ServerInfo::Get(MYSQL& mysql) {
    const char* server_type_c_str{nullptr};
    mariadb_get_info(&mysql, MARIADB_CONNECTION_SERVER_TYPE, &server_type_c_str);
    std::uint64_t server_version{0};
    mariadb_get_info(&mysql, MARIADB_CONNECTION_SERVER_VERSION_ID, &server_version);

    std::string server_type_str{server_type_c_str};
    const auto server_type = ParseServerType(server_type_str);

    return ServerInfo{std::move(server_type_str), server_version, server_type};
}

}  // namespace storages::mysql::impl::metadata

USERVER_NAMESPACE_END
