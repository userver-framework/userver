#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include <userver/crypto/certificate.hpp>
#include <userver/crypto/private_key.hpp>
#include <userver/crypto/ssl_ctx.hpp>
#include <userver/server/request/request_config.hpp>
#include <userver/storages/secdist/secdist.hpp>
#include <userver/yaml_config/yaml_config.hpp>

#include <server/http/error_pages.hpp>

#include "connection_config.hpp"

USERVER_NAMESPACE_BEGIN

namespace server::net {

struct PortConfig {
    std::string unix_socket_path;
    std::filesystem::perms unix_socket_perms{static_cast<std::filesystem::perms>(0600)};
    uint16_t port = 0;
    std::string address = "::";
    std::optional<int> listen_socket_fd;

    bool tls{false};
    crypto::CertificatesChain tls_cert_chain;
    std::string tls_private_key_path;
    std::string tls_private_key_passphrase_name;
    crypto::PrivateKey tls_private_key;
    std::vector<crypto::Certificate> tls_certificate_authorities;

    std::optional<crypto::SslCtx> ssl_ctx;

    void ReadTlsSettings(const storages::secdist::SecdistConfig& secdist);
    void InitSslCtx();
};

struct ListenerConfig {
    ConnectionConfig connection_config;
    request::HttpRequestConfig handler_defaults;
    http::ErrorPages error_pages;
    int backlog = 1024;  // truncated to net.core.somaxconn
    size_t max_connections = 32768;
    std::optional<size_t> shards;
    std::optional<std::string> task_processor;

    std::vector<PortConfig> ports;
};

ListenerConfig Parse(const yaml_config::YamlConfig& value, formats::parse::To<ListenerConfig>);

}  // namespace server::net

USERVER_NAMESPACE_END
