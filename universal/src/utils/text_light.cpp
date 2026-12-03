#include <userver/utils/text_light.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <climits>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <sstream>
#include <unordered_map>
#include <utility>

#include <fmt/format.h>
#include <fmt/ranges.h>

#include <userver/utils/assert.hpp>

#include <utils/impl/byte_utils.hpp>

USERVER_NAMESPACE_BEGIN

namespace utils::text {

namespace {

template <typename String>
std::vector<String> SplitImpl(std::string_view str, std::string_view sep, SplitFlags split_flags) {
    std::vector<String> result;

    std::array<bool, UCHAR_MAX + 1> is_separator{};
    for (const unsigned char ch : sep) {
        is_separator[ch] = true;
    }

    std::size_t token_begin = 0;
    for (std::size_t pos = 0; pos < str.size(); ++pos) {
        if (!is_separator[static_cast<unsigned char>(str[pos])]) {
            continue;
        }
        result.emplace_back(str.substr(token_begin, pos - token_begin));
        if (split_flags == SplitFlags::kCompressAdjacentSeparators) {
            while (pos + 1 < str.size() && is_separator[static_cast<unsigned char>(str[pos + 1])]) {
                ++pos;
            }
        }
        token_begin = pos + 1;
    }
    result.emplace_back(str.substr(token_begin));
    return result;
}

}  // namespace

std::string Trim(std::string_view str) { return std::string(TrimView(str)); }

std::string Trim(std::string&& str) {
    str = TrimView(str);
    return std::move(str);
}

std::string_view TrimView(std::string_view str) {
    const auto start = std::find_if_not(str.begin(), str.end(), IsAsciiSpace);
    if (start == str.end()) {
        return {};
    }
    const auto end = std::find_if_not(str.rbegin(), str.rend(), IsAsciiSpace).base();
    return str.substr(start - str.begin(), end - start);
}

std::vector<std::string> Split(std::string_view str, std::string_view sep, SplitFlags split_flags) {
    return SplitImpl<std::string>(str, sep, split_flags);
}

std::vector<std::string_view> SplitIntoStringViewVector(std::string_view str, std::string_view sep) {
    return SplitImpl<std::string_view>(str, sep, SplitFlags::kNone);
}

std::string Join(const std::vector<std::string>& strs, std::string_view sep) {
    return fmt::format("{}", fmt::join(strs, sep));
}

std::string Format(double value, int ndigits) {
    std::stringstream res;
    res << std::setprecision(ndigits) << value;
    return res.str();
}

bool ICaseStartsWith(std::string_view hay, std::string_view needle) noexcept {
    return utils::impl::CaseInsensitiveEqual{}(hay.substr(0, needle.size()), needle);
}

bool ICaseEndsWith(std::string_view hay, std::string_view needle) noexcept {
    return hay.size() >= needle.size() &&
           utils::impl::CaseInsensitiveEqual{}(hay.substr(hay.size() - needle.size()), needle);
}

std::string RemoveQuotes(std::string_view str) {
    if (str.empty()) {
        return {};
    }
    if (str.front() != '"' || str.back() != '"') {
        return std::string{str};
    }
    return std::string{str.substr(1, str.size() - 2)};
}

bool IsAscii(char ch) noexcept { return static_cast<unsigned char>(ch) <= 127; }

void AsciiToLower(std::string& str) noexcept {
    UASSERT(IsAscii(str));
    for (auto& ch : str) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
}

bool IsAsciiSpace(char ch) noexcept {
    switch (ch) {
        case ' ':
        case '\f':
        case '\n':
        case '\r':
        case '\t':
        case '\v':
            return true;
        default:;
    }
    return false;
}

namespace {

std::size_t CountAsciiCodePoints(std::string_view text) noexcept {
    constexpr std::uint64_t kHighBits = UINT64_C(0x8080808080808080);
    constexpr auto kWordSize = sizeof(std::uint64_t);
    auto load_word = [](const char* data) noexcept {
        std::uint64_t word;
        std::memcpy(&word, data, sizeof(word));
        return word;
    };

    std::size_t offset = 0;
    while (text.size() - offset >= 2 * kWordSize) {
        const auto* data = text.data() + offset;
        if ((load_word(data) | load_word(data + kWordSize)) & kHighBits) {
            break;
        }
        offset += 2 * kWordSize;
    }
    if (text.size() - offset >= kWordSize && !(load_word(text.data() + offset) & kHighBits)) {
        offset += kWordSize;
    }
    while (offset < text.size() && IsAscii(text[offset])) {
        ++offset;
    }
    return offset;
}

}  // namespace

bool IsAscii(std::string_view text) noexcept { return CountAsciiCodePoints(text) == text.size(); }

namespace utf8 {

namespace {
// http://www.unicode.org/versions/latest/
//
// Unicode Encoding Forms
// Table 3-7. Well-Formed UTF-8 Byte Sequences
struct InclusiveRange {
    unsigned char from;
    unsigned char to;
};

constexpr InclusiveRange kWellFormed1Bytes[][1] = {
    {{.from = 0x00, .to = 0x7f}},
};

constexpr InclusiveRange kWellFormed2Bytes[][2] = {
    {{.from = 0xc2, .to = 0xdf}, {.from = 0x80, .to = 0xbf}},
};

constexpr InclusiveRange kWellFormed3Bytes[][3] = {
    {{.from = 0xe0, .to = 0xe0}, {.from = 0xa0, .to = 0xbf}, {.from = 0x80, .to = 0xbf}},
    {{.from = 0xe1, .to = 0xec}, {.from = 0x80, .to = 0xbf}, {.from = 0x80, .to = 0xbf}},
    {{.from = 0xed, .to = 0xed}, {.from = 0x80, .to = 0x9f}, {.from = 0x80, .to = 0xbf}},
    {{.from = 0xee, .to = 0xef}, {.from = 0x80, .to = 0xbf}, {.from = 0x80, .to = 0xbf}},
};

constexpr InclusiveRange kWellFormed4Bytes[][4] = {
    {{.from = 0xf0, .to = 0xf0}, {.from = 0x90, .to = 0xbf}, {.from = 0x80, .to = 0xbf}, {.from = 0x80, .to = 0xbf}},
    {{.from = 0xf1, .to = 0xf3}, {.from = 0x80, .to = 0xbf}, {.from = 0x80, .to = 0xbf}, {.from = 0x80, .to = 0xbf}},
    {{.from = 0xf4, .to = 0xf4}, {.from = 0x80, .to = 0x8f}, {.from = 0x80, .to = 0xbf}, {.from = 0x80, .to = 0xbf}},
};

constexpr unsigned char kMinFirstByteValueFor2ByteCodePoint = kWellFormed2Bytes[0][0].from;
constexpr unsigned char kMinFirstByteValueFor3ByteCodePoint = kWellFormed3Bytes[0][0].from;
constexpr unsigned char kMinFirstByteValueFor4ByteCodePoint = kWellFormed4Bytes[0][0].from;

template <std::size_t Rows, std::size_t Columns>
bool IsValidBytes(std::string_view bytes, const InclusiveRange (&range)[Rows][Columns]) noexcept {
    for (std::size_t row = 0; row < Rows; ++row) {
        bool valid = true;
        for (std::size_t column = 0; column < Columns; ++column) {
            const InclusiveRange table_value = range[row][column];
            const auto byte = static_cast<unsigned char>(bytes[column]);

            if (table_value.from > byte || table_value.to < byte) {
                valid = false;
                break;
            }
        }

        if (valid) {
            return true;
        }
    }

    return false;
}

template <std::size_t Rows, std::size_t Width>
std::size_t CountCodePointRun(std::string_view text, const InclusiveRange (&ranges)[Rows][Width]) noexcept {
    std::size_t count = 0;
    while (text.size() >= Width && IsValidBytes(text, ranges)) {
        text.remove_prefix(Width);
        ++count;
    }
    return count;
}

size_t FindTruncatedEndingCorrectSize(std::string_view str) {
    if (str.empty()) {
        return str.size();
    }

    // check if `str` ends with 1-byte character
    if (!(str.back() & 0x80)) {
        return str.size();
    }

    // no symbol with a length > 4 => no proper prefix with a length > 3
    const size_t max_suffix_len = std::min(str.size(), std::size_t{3});
    for (size_t suffix_len = 1; suffix_len <= max_suffix_len; ++suffix_len) {
        const size_t pos = str.size() - suffix_len;

        // first byte of a multibyte character
        if ((str[pos] & 0xc0) == 0xc0) {
            const size_t expected_len = utf8::CodePointLengthByFirstByte(str[pos]);
            // check if current suffix is a proper prefix of some multibyte character
            if (expected_len > suffix_len) {
                return str.size() - suffix_len;
            } else {  // else character is not truncated or `str` was not in utf-8
                return str.size();
            }
        }

        // Check if current byte is a continuation byte of a multibyte character.
        // If not then `str` is not a truncated utf-8 string.
        if ((str[pos] & 0xc0) != 0x80) {
            return str.size();
        }
    }

    return str.size();
}

bool IsWellFormedCodePoint(std::string_view text, std::size_t code_point_length) noexcept {
    if (text.size() < code_point_length) {
        return false;
    }

    switch (code_point_length) {
        case 1:
            return IsValidBytes(text, utf8::kWellFormed1Bytes);
        case 2:
            return IsValidBytes(text, utf8::kWellFormed2Bytes);
        case 3:
            return IsValidBytes(text, utf8::kWellFormed3Bytes);
        case 4:
            return IsValidBytes(text, utf8::kWellFormed4Bytes);
        default:
            UASSERT_MSG(false, "Invalid UTF-8 code point length");
    }

    return false;
}

}  // namespace

std::size_t CodePointLengthByFirstByte(char c) noexcept {
    const auto uc = static_cast<unsigned char>(c);

    if (uc < kMinFirstByteValueFor2ByteCodePoint) {
        return 1;
    } else if (uc < kMinFirstByteValueFor3ByteCodePoint) {
        return 2;
    } else if (uc < kMinFirstByteValueFor4ByteCodePoint) {
        return 3;
    }

    return 4;
}

bool IsWellFormedCodePoint(std::string_view text) noexcept {
    UASSERT(!text.empty());

    const auto code_point_length = CodePointLengthByFirstByte(text[0]);
    return IsWellFormedCodePoint(text, code_point_length);
}

bool IsValid(std::string_view text) noexcept {
    while (!text.empty()) {
        const auto code_point_length = CodePointLengthByFirstByte(text[0]);
        if (!IsWellFormedCodePoint(text.substr(0, code_point_length))) {
            return false;
        }
        text.remove_prefix(code_point_length);
    }

    return true;
}

std::size_t GetCodePointsCount(std::string_view text) {
    std::size_t count = 0;
    while (!text.empty()) {
        const auto width = CodePointLengthByFirstByte(text.front());
        std::size_t run = 0;
        switch (width) {
            case 1:
                run = CountAsciiCodePoints(text);
                break;
            case 2:
                run = CountCodePointRun(text, kWellFormed2Bytes);
                break;
            case 3:
                run = CountCodePointRun(text, kWellFormed3Bytes);
                break;
            case 4:
                run = CountCodePointRun(text, kWellFormed4Bytes);
                break;
        }
        if (run == 0) {
            throw std::runtime_error("GetCodePointsCount: text is not in utf-8");
        }
        text.remove_prefix(run * width);
        count += run;
    }
    return count;
}

void TrimTruncatedEnding(std::string& str) {
    const size_t correct_size = FindTruncatedEndingCorrectSize(std::string_view{str});
    UASSERT_MSG(
        correct_size <= str.size(),
        "Function FindTruncatedEndingCorrectSize is broken: "
        "'correct_size' cannot be greater than 'str'"
    );

    if (correct_size < str.size()) {
        str.resize(correct_size);
    }
}

void TrimViewTruncatedEnding(std::string_view& view) {
    const size_t correct_size = FindTruncatedEndingCorrectSize(view);
    UASSERT_MSG(
        correct_size <= view.size(),
        "Function FindTruncatedEndingCorrectSize is broken: "
        "'correct_size' cannot be greater than 'view'"
    );

    if (correct_size < view.size()) {
        view = std::string_view{view.data(), correct_size};
    }
}

std::size_t GetTextPosByCodePointPos(std::string_view text, std::size_t pos) noexcept {
    size_t text_pos = 0;
    while (text_pos < text.size() && pos > 0) {
        text_pos += CodePointLengthByFirstByte(text[text_pos]);
        pos--;
    }
    return std::min(text_pos, text.length());
}

void RemovePrefix(std::string& text, std::size_t count) noexcept {
    text.erase(0, GetTextPosByCodePointPos(text, count));
}

void RemoveViewPrefix(std::string_view& text, std::size_t count) noexcept {
    text.remove_prefix(GetTextPosByCodePointPos(text, count));
}

void TakePrefix(std::string& text, std::size_t count) noexcept { text.erase(GetTextPosByCodePointPos(text, count)); }

void TakeViewPrefix(std::string_view& text, std::size_t count) noexcept {
    text = text.substr(0, GetTextPosByCodePointPos(text, count));
}

}  // namespace utf8

bool IsUtf8(std::string_view text) noexcept { return utf8::IsValid(text); }

bool IsPrintable(std::string_view text, bool ascii_only) noexcept {
    if (ascii_only) {
        return std::ranges::all_of(text, [](int c) { return (c >= 32 && c <= 126); });
    }

    return IsUtf8(text) && !std::ranges::any_of(text, [](int c) { return ((c >= 0 && c <= 31) || c == 127); });
}

bool IsCString(std::string_view text) noexcept { return text.find('\0') == std::string::npos; }

std::string CamelCaseToSnake(std::string_view camel) {
    std::string snake;

    if (!camel.empty()) {
        snake += static_cast<char>(std::tolower(camel[0]));
        for (size_t i = 1; i < camel.size(); ++i) {
            if (std::isupper(camel[i])) {
                snake += '_';
                snake += static_cast<char>(std::tolower(camel[i]));
            } else {
                snake += camel[i];
            }
        }
    }

    return snake;
}

std::string SnakeCaseToCamel(std::string_view snake) {
    std::string camel;

    bool next_upper = true;
    for (const char c : snake) {
        if (next_upper) {
            camel += static_cast<char>(std::toupper(c));
            next_upper = false;
        } else if (c == '_') {
            next_upper = true;
        } else {
            camel += static_cast<char>(std::tolower(c));
        }
    }

    return camel;
}

}  // namespace utils::text

USERVER_NAMESPACE_END
