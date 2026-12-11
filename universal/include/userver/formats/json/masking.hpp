#pragma once

/// @file userver/formats/json/masking.hpp
/// @brief Streaming JSON masking for bounded log output.

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

USERVER_NAMESPACE_BEGIN

namespace formats::json {

/// @brief A sequence of object member names.
///
/// Arrays do not consume a segment.
using MaskingPath = std::vector<std::string>;

/// @brief Whether paths select hidden or visible subtrees.
enum class MaskingListMode {
    kBlacklist,  ///< Mask the selected paths and their complete subtrees.
    kWhitelist,  ///< Preserve only the selected paths and their subtrees.
};

/// @brief Settings for compiling JSON masking rules.
struct MaskingOptions final {
    MaskingListMode mode{MaskingListMode::kBlacklist};  ///< Whether paths select hidden or visible subtrees.
    std::optional<std::string> stub{};                  ///< Optional UTF-8 stub override. May be empty.
};

struct MaskedJson;

/// @brief Immutable compiled masking rules, cheaply copyable and safe to share.
///
/// Rvalues are copied, so the source remains usable.
///
/// A whole segment "*" matches any member name unless an exact child exists.
/// Exact and wildcard branches are not merged or retried on a later mismatch.
///
/// An empty path selects the root. Empty blacklists preserve everything;
/// empty whitelists mask everything. Incomplete whitelist paths hide scalars.
class MaskingRules final {
public:
    /// @brief Compile paths once and store the resolved UTF-8 masking stub.
    ///
    /// The default stub is `...`. An empty string is a valid override.
    /// Objects and arrays wrap the stub text in braces and brackets.
    ///
    /// @throws std::invalid_argument if the stub is not valid UTF-8.
    explicit MaskingRules(const std::vector<MaskingPath>& paths = {}, MaskingOptions options = {});

    MaskingRules(const MaskingRules&) = default;
    MaskingRules& operator=(const MaskingRules&) = default;

private:
    struct Impl;
    std::shared_ptr<const Impl> impl_;

    friend MaskedJson MaskJson(std::string_view, const MaskingRules&, std::size_t);
    friend MaskedJson MaskJson(std::string_view, const MaskingRules&, const MaskingRules&, std::size_t);
};

/// @brief Why JSON masking finished.
enum class MaskingStatus {
    kSuccess,       ///< The entire input was processed successfully.
    kLimitReached,  ///< Processing stopped because the output budget was reached.
    kParseError,    ///< Parsing failed before reaching the output budget.
};

/// @brief Masked JSON or its UTF-8-safe prefix on budget exhaustion or a parsing error.
struct MaskedJson final {
    std::string text;                               ///< Complete JSON or a UTF-8-safe prefix without a suffix.
    MaskingStatus status{MaskingStatus::kSuccess};  ///< Why masking finished.
};

/// @brief Mask JSON using RapidJSON streaming parsing and serialization.
///
/// Scalars use the configured stub; objects and arrays wrap its text in braces
/// and brackets. Without a stub override these become "...", "{...}", and "[...]".
///
/// Output is compact JSON until @p log_limit bytes are produced; then parsing
/// stops and the result may be incomplete JSON. No suffix is added.
/// Reaching the budget, even exactly, sets @ref formats::json::MaskingStatus::kLimitReached;
/// the unread input suffix is not validated. A zero budget skips parsing.
/// A single input token may be fully decoded before its SAX callback runs.
///
/// Invalid JSON, invalid UTF-8, or excessive nesting encountered before reaching
/// the budget sets @ref formats::json::MaskingStatus::kParseError and preserves
/// the output already emitted. No suffix is added. Rules and input are never modified.
MaskedJson MaskJson(std::string_view input, const MaskingRules& rules, std::size_t log_limit);

/// @overload
/// Apply both rulesets in one parse. A whitelist runs before a blacklist. For equal modes @p rules runs first.
/// If @p additional_rules supplies a stub, it overrides the stub in @p rules.
MaskedJson MaskJson(
    std::string_view input,
    const MaskingRules& rules,
    const MaskingRules& additional_rules,
    std::size_t log_limit
);

}  // namespace formats::json

USERVER_NAMESPACE_END
