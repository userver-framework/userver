#include <gtest/gtest.h>

#include <string>
#include <string_view>

#include <userver/compression/gzip.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

using namespace std::literals;

// Produced by 'printf hello | gzip -n -c'.
constexpr std::string_view kGzipHello =
    "\x1f\x8b\x08\x00\x00\x00\x00\x00\x00\x03\xcb\x48\xcd\xc9\xc9\x07"
    "\x00\x86\xa6\x10\x36\x05\x00\x00\x00"sv;

// The same member with FHCRC set and the header CRC16 (a7 77) before the deflate data.
constexpr std::string_view kGzipHelloWithHeaderChecksum =
    "\x1f\x8b\x08\x02\x00\x00\x00\x00\x00\x03\xa7\x77\xcb\x48\xcd\xc9\xc9\x07"
    "\x00\x86\xa6\x10\x36\x05\x00\x00\x00"sv;

constexpr auto kZlibEmpty = "\x78\x9c\x03\x00\x00\x00\x00\x01"sv;

constexpr int kFastCompressionLevel = 2;
constexpr int kSlowCompressionLevel = 8;

std::string WithInvalidPayloadChecksum() {
    std::string compressed{kGzipHello};
    // The gzip footer starts with the CRC32 and ends with the original size.
    compressed[compressed.size() - 8] ^= 1;
    return compressed;
}

}  // namespace

TEST(Gzip, CompressEmpty) {
    const std::string original;

    const auto compressed = compression::gzip::Compress(original);
    const auto decompressed = compression::gzip::Decompress(compressed, 0);

    EXPECT_TRUE(compressed.starts_with("\x1f\x8b\x08"));
    EXPECT_EQ(compressed, compression::gzip::Compress(original, compression::gzip::kDefaultCompressionLevel));
    EXPECT_EQ(decompressed, original);
}

TEST(Gzip, CompressLargeRepetitive) {
    const std::string original(1024 * 1024, 'a');

    const auto fast = compression::gzip::Compress(original, kFastCompressionLevel);
    const auto slow = compression::gzip::Compress(original, kSlowCompressionLevel);

    EXPECT_EQ(compression::gzip::Decompress(fast, original.size()), original);
    EXPECT_EQ(compression::gzip::Decompress(slow, original.size()), original);
    EXPECT_NE(fast, slow);
    EXPECT_LT(slow.size(), original.size());
}

TEST(Gzip, DecompressConcatenatedMembers) {
    constexpr std::string_view kExpected = "hello world";
    const auto compressed = std::string{kGzipHello} + compression::gzip::Compress(" world");

    EXPECT_EQ(compression::gzip::Decompress(compressed, kExpected.size()), kExpected);
    EXPECT_THROW(compression::gzip::Decompress(compressed, kExpected.size() - 1), compression::TooBigError);
}

TEST(Gzip, RejectsZlibWrapper) {
    EXPECT_THROW(compression::gzip::Decompress(kZlibEmpty, 0), compression::DecompressionError);
}

TEST(Gzip, DecompressTruncatedFooter) {
    const auto truncated = kGzipHello.substr(0, kGzipHello.size() - 1);

    EXPECT_THROW(compression::gzip::Decompress(truncated, 5), compression::DecompressionError);
}

TEST(Gzip, DecompressInvalidChecksum) {
    EXPECT_THROW(compression::gzip::Decompress(WithInvalidPayloadChecksum(), 5), compression::DecompressionError);
}

TEST(Gzip, DecompressInvalidUncompressedSize) {
    std::string compressed{kGzipHello};
    // ISIZE occupies the last four bytes of the footer.
    compressed[compressed.size() - 4] ^= 1;
    EXPECT_THROW(compression::gzip::Decompress(compressed, 5), compression::DecompressionError);
}

TEST(Gzip, DecompressInvalidHeaderChecksum) {
    ASSERT_EQ(compression::gzip::Decompress(kGzipHelloWithHeaderChecksum, 5), "hello");

    std::string compressed{kGzipHelloWithHeaderChecksum};
    compressed[10] ^= 1;
    EXPECT_THROW(compression::gzip::Decompress(compressed, 5), compression::DecompressionError);
}

TEST(Gzip, DecompressSizeLimitTakesPrecedenceOverInvalidChecksum) {
    EXPECT_THROW(compression::gzip::Decompress(WithInvalidPayloadChecksum(), 4), compression::TooBigError);
}

USERVER_NAMESPACE_END
