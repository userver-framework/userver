#include <userver/compression/gzip.hpp>

#include <algorithm>
#include <ios>
#include <limits>
#include <new>
#include <string>

#include <zlib.h>

#include <userver/utils/fast_scope_guard.hpp>

USERVER_NAMESPACE_BEGIN

namespace compression::gzip {

namespace {

// zlib selects gzip framing when 16 is added to the window size.
constexpr int kGzipWindowBits = MAX_WBITS + 16;
constexpr int kDefaultMemLevel = 8;
constexpr std::size_t kBufferSize = 4096;

template <typename Error>
void CheckStatus(int status) {
    if (status == Z_MEM_ERROR) {
        throw std::bad_alloc{};
    }
    if (status != Z_OK && status != Z_STREAM_END) {
        throw Error(zError(status));
    }
}

void SupplyInput(z_stream& stream, std::string_view& remaining) {
    if (stream.avail_in == 0 && !remaining.empty()) {
        // zlib uses uInt for chunk sizes, even on 64-bit systems.
        const auto size = std::min<std::size_t>(remaining.size(), std::numeric_limits<uInt>::max());
        stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(remaining.data()));
        stream.avail_in = static_cast<uInt>(size);
        remaining.remove_prefix(size);
    }
}

}  // namespace

const int kDefaultCompressionLevel = Z_DEFAULT_COMPRESSION;

std::string Decompress(std::string_view compressed, size_t max_size) {
    z_stream stream{};
    CheckStatus<ErrWithCode>(inflateInit2(&stream, kGzipWindowBits));
    const utils::FastScopeGuard cleanup{[&stream]() noexcept { inflateEnd(&stream); }};

    std::string decompressed;
    char buffer[kBufferSize];
    while (true) {
        SupplyInput(stream, compressed);
        stream.next_out = reinterpret_cast<Bytef*>(buffer);
        stream.avail_out = sizeof(buffer);
        const int status = inflate(&stream, Z_NO_FLUSH);

        const auto produced = sizeof(buffer) - stream.avail_out;
        // inflate can emit bytes and report a corrupt footer in the same call.
        if (produced > max_size - decompressed.size()) {
            throw TooBigError();
        }
        CheckStatus<ErrWithCode>(status);
        decompressed.append(buffer, produced);

        if (status == Z_STREAM_END) {
            if (stream.avail_in == 0 && compressed.empty()) {
                return decompressed;
            }
            // A gzip stream can contain multiple consecutive members.
            CheckStatus<ErrWithCode>(inflateReset(&stream));
        }
    }
}

std::string Compress(std::string_view data, int compression_level) {
    gz_header header{};
    header.os = 255;  // Keep the gzip header independent of the host OS.
    z_stream stream{};
    CheckStatus<std::ios_base::failure>(
        deflateInit2(&stream, compression_level, Z_DEFLATED, kGzipWindowBits, kDefaultMemLevel, Z_DEFAULT_STRATEGY)
    );
    const utils::FastScopeGuard cleanup{[&stream]() noexcept { deflateEnd(&stream); }};

    CheckStatus<std::ios_base::failure>(deflateSetHeader(&stream, &header));

    std::string compressed;
    char buffer[kBufferSize];
    while (true) {
        SupplyInput(stream, data);
        stream.next_out = reinterpret_cast<Bytef*>(buffer);
        stream.avail_out = sizeof(buffer);
        const int status = deflate(&stream, data.empty() ? Z_FINISH : Z_NO_FLUSH);
        CheckStatus<std::ios_base::failure>(status);
        compressed.append(buffer, sizeof(buffer) - stream.avail_out);
        if (status == Z_STREAM_END) {
            return compressed;
        }
    }
}

}  // namespace compression::gzip

USERVER_NAMESPACE_END
