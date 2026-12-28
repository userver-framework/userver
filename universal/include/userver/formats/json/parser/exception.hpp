#pragma once

/// @file userver/formats/json/parser/exception.hpp
/// @brief Exception types for JSON streaming parsers.
/// @ingroup userver_universal

#include <cstddef>
#include <string_view>

#include <userver/compiler/impl/lifetime.hpp>
#include <userver/formats/json/exception.hpp>

USERVER_NAMESPACE_BEGIN

namespace formats::json::parser {

class BaseError : public formats::json::Exception {
public:
    using Exception::Exception;

    BaseError(const BaseError&) = default;
    BaseError(BaseError&&) = default;
    BaseError& operator=(const BaseError&) = default;
    BaseError& operator=(BaseError&&) = default;

    ~BaseError() override;
};

class ParseError : public BaseError {
public:
    /// @brief Creates a parsing error when the input offset is unavailable.
    ParseError(std::string_view path, std::string_view what);

    /// @brief Creates a parsing error for the specified input offset and path.
    ParseError(std::size_t pos, std::string_view path, std::string_view what);

    ParseError(const ParseError&) = default;
    ParseError(ParseError&&) = default;
    ParseError& operator=(const ParseError&) = default;
    ParseError& operator=(ParseError&&) = default;

    ~ParseError() override;

    /// @brief Returns the parser path, or `/` for the document root.
    std::string_view GetPath() const noexcept USERVER_IMPL_LIFETIME_BOUND;

private:
    std::size_t path_offset_;
    std::size_t path_size_;
};

class InternalParseError : public BaseError {
public:
    using BaseError::BaseError;

    InternalParseError(const InternalParseError&) = default;
    InternalParseError(InternalParseError&&) = default;
    InternalParseError& operator=(const InternalParseError&) = default;
    InternalParseError& operator=(InternalParseError&&) = default;

    ~InternalParseError() override;
};

}  // namespace formats::json::parser

USERVER_NAMESPACE_END
