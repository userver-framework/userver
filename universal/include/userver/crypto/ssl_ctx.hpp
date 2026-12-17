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
    /// @brief Whether to load the default CA file and directory for a TLS client.
    enum class DefaultCertAuthorities {
        kLoad,  ///< Load the default CA certificates.
        kSkip,  ///< Start with an empty trust store.
    };

    static SslCtx CreateServerTlsContext(
        const crypto::CertificatesChain& cert_chain,
        const crypto::PrivateKey& key,
        const std::vector<crypto::Certificate>& extra_cert_authorities = {}
    );

    /// @brief Creates a TLS context for a client connection.
    ///
    /// A non-empty @a server_name enables certificate verification and checks the hostname or IP
    /// address against @a server_name. An empty @a server_name disables server certificate verification.
    /// Set @a default_cas to `kSkip` to start with an empty trust store.
    static SslCtx CreateClientTlsContext(
        std::string_view server_name,
        DefaultCertAuthorities default_cas = DefaultCertAuthorities::kLoad
    );

    /// @brief Creates a TLS context for a client connection with a client certificate.
    ///
    /// Verification is enabled if @a server_name or @a extra_cert_authorities is non-empty.
    /// @a extra_cert_authorities extends the default set of trusted CA certificates.
    /// Set @a default_cas to `kSkip` to load only @a extra_cert_authorities.
    /// The hostname or IP address is checked only if @a server_name is non-empty.
    static SslCtx CreateClientTlsContext(
        std::string_view server_name,
        const crypto::Certificate& cert,
        const crypto::PrivateKey& key,
        const std::vector<crypto::Certificate>& extra_cert_authorities = {},
        DefaultCertAuthorities default_cas = DefaultCertAuthorities::kLoad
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
