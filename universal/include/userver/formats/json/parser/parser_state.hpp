#pragma once

/// @file userver/formats/json/parser/parser_state.hpp
/// @brief @copybrief formats::json::parser::ParserState
/// @ingroup userver_universal

#include <string>
#include <string_view>

#include <userver/utils/fast_pimpl.hpp>

USERVER_NAMESPACE_BEGIN

namespace formats::json::parser {

class BaseParser;
class ParserHandler;

/// @brief Parser stack and streaming driver for JSON SAX parsing.
class ParserState final {
public:
    /// Captures the SAX backend selected by the `use-simdjson-parsing` service experiment.
    ParserState();
    ParserState(const ParserState&) = delete;
    ParserState(ParserState&&) = delete;
    ~ParserState();

    ParserState& operator=(const ParserState&) = delete;

    void PushParser(BaseParser& parser);

    /// Parses one JSON document using the backend selected at construction.
    /// With simdjson, input must be UTF-8, integers must fit in signed or unsigned 64-bit, and floats must be finite.
    void ProcessInput(std::string_view input);

    void PopMe(BaseParser& parser);

    [[noreturn]] void ThrowError(const std::string& err_msg);

    std::string GetCurrentPath() const;

private:
    BaseParser& GetTopParser() const;

    void ProcessInputWithRapidJson(std::string_view input);

    void ProcessInputWithSimdjson(std::string_view input);

    struct Impl;
    utils::FastPimpl<Impl, 792, 8> impl_;

    friend class ParserHandler;
};

}  // namespace formats::json::parser

USERVER_NAMESPACE_END
