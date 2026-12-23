#include <userver/utils/graphite.hpp>

#include <cctype>
#include <string_view>

USERVER_NAMESPACE_BEGIN

namespace utils::graphite {

namespace {

constexpr std::string_view kPrintablePunctuation = "-_:=/[]()\"?";

/* ^[-_0-9a-zA-Z.:=/\[\]()"?]+$ */
bool IsPrintable(char c) {
    // std::strchr treats the terminating null byte as part of the string, so a NUL
    // byte would be reported as printable and copied into the metric name as is.
    if (kPrintablePunctuation.find(c) != std::string_view::npos) {
        return true;
    }
    if ('a' <= c && c <= 'z') {
        return true;
    }
    if ('A' <= c && c <= 'Z') {
        return true;
    }
    if (isdigit(c)) {
        return true;
    }

    return false;
}

}  // namespace

std::string EscapeName(std::string_view s) {
    std::string result;
    result.reserve(s.size());
    for (auto c : s) {
        if (IsPrintable(c)) {
            result.push_back(c);
        } else {
            result.push_back('_');
        }
    }
    return result;
}

}  // namespace utils::graphite

USERVER_NAMESPACE_END
