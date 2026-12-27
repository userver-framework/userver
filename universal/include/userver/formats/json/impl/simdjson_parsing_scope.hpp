#pragma once

#include <cstdint>

USERVER_NAMESPACE_BEGIN

namespace formats::json::impl {

enum class ParsingBackend : std::uint8_t {
    /// Use the legacy RapidJSON parser.
    kRapidJson,
    /// Use simdjson for buffered input.
    kSimdjson,
};

/// Selects simdjson for automatic JSON backend selection for the lifetime of a component manager.
/// Scope changes must be serialized. Parsing may run concurrently with them.
class SimdjsonParsingScope final {
public:
    explicit SimdjsonParsingScope(ParsingBackend backend) noexcept;

    SimdjsonParsingScope(const SimdjsonParsingScope&) = delete;
    SimdjsonParsingScope& operator=(const SimdjsonParsingScope&) = delete;
    ~SimdjsonParsingScope();

private:
    const ParsingBackend previous_backend_;
};

}  // namespace formats::json::impl

USERVER_NAMESPACE_END
