#include <userver/formats/json/parser/exception.hpp>

#include <string>

#include <userver/compiler/impl/nodebug.hpp>
#include <userver/formats/common/path.hpp>
#include <userver/utils/algo.hpp>
#include <userver/utils/string_literal.hpp>

USERVER_NAMESPACE_BEGIN

namespace formats::json::parser {

namespace {

constexpr utils::StringLiteral kPositionPrefix = "Parse error at pos ";
constexpr utils::StringLiteral kUnknownPositionPrefix = "Parse error at unknown position";
constexpr utils::StringLiteral kPathPrefix = ", path '";
constexpr utils::StringLiteral kPathSuffix = "': ";

}  // namespace

ParseError::ParseError(std::string_view path, std::string_view what)
    : BaseError(utils::StrCat(kUnknownPositionPrefix, kPathPrefix, path, kPathSuffix, what)),
      path_offset_(kUnknownPositionPrefix.size() + kPathPrefix.size()),
      path_size_(path.size())
{}

ParseError::ParseError(std::size_t pos, std::string_view path, std::string_view what)
    : BaseError(utils::StrCat(kPositionPrefix, std::to_string(pos), kPathPrefix, path, kPathSuffix, what)),
      path_offset_(GetMessage().size() - what.size() - kPathSuffix.size() - path.size()),
      path_size_(path.size())
{}

std::string_view ParseError::GetPath() const noexcept USERVER_IMPL_LIFETIME_BOUND {
    if (path_size_ == 0) {
        return common::kPathRoot;
    }
    const auto message = GetMessage();
    return path_offset_ <= message.size() ? message.substr(path_offset_, path_size_) : std::string_view{};
}

// vtable anchor functions
USERVER_IMPL_NODEBUG BaseError::~BaseError() = default;
USERVER_IMPL_NODEBUG ParseError::~ParseError() = default;
USERVER_IMPL_NODEBUG InternalParseError::~InternalParseError() = default;

}  // namespace formats::json::parser

USERVER_NAMESPACE_END
