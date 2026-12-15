#include <userver/clients/http/expected_status_codes.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <stdexcept>

#include <fmt/format.h>

USERVER_NAMESPACE_BEGIN

namespace clients::http {

namespace {

// Sorted values of named http::StatusCode errors; each position is a bit index.
constexpr std::array kSupportedStatusCodes{
    400, 401, 402, 403, 404, 405, 406, 407, 408, 409, 410, 411, 412, 413, 414, 415, 416, 417, 418,
    419, 420, 421, 422, 423, 424, 425, 426, 428, 429, 431, 444, 451, 494, 495, 496, 497, 498, 499,
    500, 501, 502, 503, 504, 505, 506, 507, 508, 509, 510, 511, 520, 522, 523, 524, 525, 526,
};
static_assert(kSupportedStatusCodes.size() <= 64);
static_assert(std::ranges::is_sorted(kSupportedStatusCodes));
static_assert(std::ranges::adjacent_find(kSupportedStatusCodes) == std::ranges::end(kSupportedStatusCodes));

constexpr int kMinHttpStatusCode = kSupportedStatusCodes.front();
constexpr int kMaxHttpStatusCode = kSupportedStatusCodes.back();
constexpr std::uint8_t kUnsupportedStatusIndex = 64;

// A lookup entry is either the bit index or kUnsupportedStatusIndex for a gap.
constexpr auto kStatusCodeToIndex = [] {
    std::array<std::uint8_t, kMaxHttpStatusCode - kMinHttpStatusCode + 1> result{};
    result.fill(kUnsupportedStatusIndex);
    for (std::size_t index = 0; index < kSupportedStatusCodes.size(); ++index) {
        const auto offset = static_cast<std::size_t>(kSupportedStatusCodes[index] - kMinHttpStatusCode);
        result[offset] = static_cast<std::uint8_t>(index);
    }
    return result;
}();

std::uint64_t GetStatusBit(USERVER_NAMESPACE::http::StatusCode status) {
    const auto code = static_cast<int>(status);
    if (code < kMinHttpStatusCode || code > kMaxHttpStatusCode) {
        return 0;
    }
    const auto index = kStatusCodeToIndex[static_cast<std::size_t>(code - kMinHttpStatusCode)];
    if (index == kUnsupportedStatusIndex) {
        return 0;
    }
    return std::uint64_t{1} << index;
}

}  // namespace

ExpectedStatusCodes::ExpectedStatusCodes(std::initializer_list<USERVER_NAMESPACE::http::StatusCode> status_codes) {
    for (const auto status : status_codes) {
        Set(status, true);
    }
}

void ExpectedStatusCodes::Set(USERVER_NAMESPACE::http::StatusCode status, bool expected) {
    const auto bit = GetStatusBit(status);
    if (!bit) {
        throw std::invalid_argument(fmt::format(
            "Expected HTTP status code {} is not a named HTTP error status (400 or above).",
            static_cast<int>(status)
        ));
    }
    if (expected) {
        status_codes_ |= bit;
    } else {
        status_codes_ &= ~bit;
    }
}

bool ExpectedStatusCodes::Contains(USERVER_NAMESPACE::http::StatusCode status_code) const {
    return status_codes_ != 0 && (status_codes_ & GetStatusBit(status_code)) != 0;
}

}  // namespace clients::http

USERVER_NAMESPACE_END
