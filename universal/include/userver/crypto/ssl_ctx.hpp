#pragma once

/// @file userver/crypto/ssl_ctx.hpp
/// @brief @copybrief crypto::SslCtx

#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include <userver/crypto/certificate.hpp>
#include <userver/crypto/private_key.hpp>
#include <userver/http/http_version.hpp>

USERVER_NAMESPACE_BEGIN

namespace crypto {

/// @ingroup userver_universal userver_containers
///
/// SSL context
class SslCtx {
public:
    static SslCtx CreateServerTlsContext(
        const crypto::CertificatesChain& cert_chain,
        const crypto::PrivateKey& key,
        const std::vector<crypto::Certificate>& extra_cert_authorities = {}
    );

    /// @brief Creates a TLS context for a client connection.
    ///
    /// A non-empty @a server_name enables server certificate verification and checks the hostname or
    /// the IP address of the certificate against @a server_name. An empty @a server_name leaves the
    /// context without server certificate verification.
    static SslCtx CreateClientTlsContext(std::string_view server_name);

    /// @brief Creates a TLS context for a client connection with a client certificate.
    ///
    /// The server certificate is verified if @a server_name or @a extra_cert_authorities is not
    /// empty. The hostname or the IP address is checked only against a non-empty @a server_name, so
    /// pinning @a extra_cert_authorities with an empty @a server_name verifies the certificate chain
    /// without checking the name.
    static SslCtx CreateClientTlsContext(
        std::string_view server_name,
        const crypto::Certificate& cert,
        const crypto::PrivateKey& key,
        const std::vector<crypto::Certificate>& extra_cert_authorities = {}
    );

    SslCtx(SslCtx&&) noexcept;
    SslCtx& operator=(SslCtx&&) noexcept;
    ~SslCtx();

    SslCtx(const SslCtx&) = delete;
    SslCtx& operator=(const SslCtx&) = delete;

    void* GetRawSslCtx() const noexcept;

    void SetHttpVersion(http::HttpVersion);
    [[nodiscard]] std::span<const unsigned char> GetAlpn() const noexcept;

private:
    void AddCertAuthorities(const std::vector<Certificate>& cert_authorities);
    void EnableVerifyClientCertificate();
    void EnableVerifyServerCertificate();
    void SetServerName(std::string_view server_name);
    void SetCertificate(const crypto::Certificate& cert);
    void SetCertificates(const crypto::CertificatesChain& cert_chain);
    void SetPrivateKey(const crypto::PrivateKey& key);

    class Impl;
    std::unique_ptr<Impl> impl_{};

    explicit SslCtx(std::unique_ptr<Impl>&& impl);
    std::span<const unsigned char> alpn_;
};

}  // namespace crypto

USERVER_NAMESPACE_END
