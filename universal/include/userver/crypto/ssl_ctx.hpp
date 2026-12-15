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
    /// A non-empty @a server_name enables verification against the default trusted CA certificates
    /// and checks the hostname or IP address against @a server_name. An empty @a server_name leaves
    /// the context without server certificate verification.
    static SslCtx CreateClientTlsContext(std::string_view server_name);

    /// @brief Creates a TLS context for a client connection with a client certificate.
    ///
    /// Verification is enabled if @a server_name or @a extra_cert_authorities is non-empty.
    /// @a extra_cert_authorities extends the default set of trusted CA certificates. A chain to a
    /// default trusted CA is accepted even if it contains none of @a extra_cert_authorities.
    /// The hostname or IP address is checked only if @a server_name is non-empty.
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
