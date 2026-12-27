#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <type_traits>
#include <utility>

#include <simdjson.h>

#include <userver/compiler/thread_local.hpp>
#include <userver/formats/json/serialize.hpp>
#include <userver/utils/assert.hpp>

USERVER_NAMESPACE_BEGIN

namespace formats::json::impl {

bool IsSimdjsonParsingEnabled() noexcept;

class SimdjsonInput final {
public:
    ~SimdjsonInput() {
        if (parser_.capacity() > 0 && parser_.capacity() <= kMaxCachedCapacity) {
            auto cached = GetCachedParser();
            *cached = std::move(parser_);
        }
    }

    simdjson::error_code Parse(std::string_view input) {
        if (input.size() > simdjson::SIMDJSON_MAXSIZE_BYTES) {
            return simdjson::CAPACITY;
        }
        padded_ = simdjson::padded_string{input};
        if (padded_.size() != input.size()) {
            return simdjson::MEMALLOC;
        }
        if (input.size() <= kMaxCachedCapacity) {
            // A SAX callback may start another parse or resume on a different thread.
            auto cached = GetCachedParser();
            parser_ = std::exchange(*cached, simdjson::ondemand::parser{});
        }
        return parser_.iterate(padded_).get(document_);
    }

    simdjson::ondemand::document& GetDocument() { return document_; }

    std::string_view GetSource() const { return padded_; }

private:
    static constexpr std::size_t kMaxCachedCapacity = 16 * 1024;

    static compiler::ThreadLocalScope<simdjson::ondemand::parser> GetCachedParser() {
        static compiler::ThreadLocal cached_parser = [] { return simdjson::ondemand::parser{}; };
        return cached_parser.Use();
    }

    simdjson::padded_string padded_;
    simdjson::ondemand::parser parser_;
    simdjson::ondemand::document document_;
};

enum class SimdjsonMode : std::uint8_t {
    /// Pass all supported numbers directly to the typed SAX handler.
    kNative,
    /// Defer floating-point numbers in exponent notation to RapidJSON to preserve its exponent limits.
    kFromString,
};

inline void CheckSimdjsonDepth(std::size_t remaining_depth) {
    if (remaining_depth == 0) {
        throw simdjson::simdjson_error{simdjson::DEPTH_ERROR};
    }
}

template <typename Value, typename Handler>
void EmitSimdjsonNull(Value& value, Handler& handler) {
    if (!value.is_null().value()) {
        throw simdjson::simdjson_error{simdjson::TAPE_ERROR};
    }
    handler.Null();
}

template <SimdjsonMode Mode, typename Value, typename Handler>
void EmitSimdjsonEvents(Value& value, Handler& handler, std::size_t remaining_depth = kDepthParseLimit + 1) {
    switch (value.type().value()) {
        case simdjson::ondemand::json_type::array: {
            impl::CheckSimdjsonDepth(remaining_depth);
            auto items = value.get_array().value();
            handler.StartArray();
            std::size_t count = 0;
            for (auto item : items) {
                auto element = std::move(item).value();
                // Dispatch these cheap literals directly to avoid a recursive call per element.
                switch (element.type().value()) {
                    case simdjson::ondemand::json_type::boolean:
                        handler.Bool(element.get_bool().value());
                        break;
                    case simdjson::ondemand::json_type::null:
                        impl::EmitSimdjsonNull(element, handler);
                        break;
                    default:
                        impl::EmitSimdjsonEvents<Mode>(element, handler, remaining_depth - 1);
                        break;
                }
                ++count;
            }
            handler.EndArray(count);
            return;
        }
        case simdjson::ondemand::json_type::object: {
            impl::CheckSimdjsonDepth(remaining_depth);
            auto fields = value.get_object().value();
            handler.StartObject();
            std::size_t count = 0;
            for (auto field : fields) {
                const auto key = field.unescaped_key().value();
                handler.Key(key.data(), key.size(), true);
                auto element = field.value().value();
                impl::EmitSimdjsonEvents<Mode>(element, handler, remaining_depth - 1);
                ++count;
            }
            handler.EndObject(count);
            return;
        }
        case simdjson::ondemand::json_type::number: {
            std::string_view token;
            if constexpr (Mode == SimdjsonMode::kFromString) {
                if constexpr (std::is_same_v<std::remove_cvref_t<Value>, simdjson::ondemand::document>) {
                    token = value.raw_json_token().value();
                } else {
                    token = value.raw_json_token();
                }
            }
            const bool is_negative = value.is_negative();
            auto number = value.get_number();
            if constexpr (Mode == SimdjsonMode::kNative &&
                          std::is_same_v<std::remove_cvref_t<Value>, simdjson::ondemand::document>)
            {
                if (number.error() == simdjson::NUMBER_ERROR) [[unlikely]] {
                    // On-Demand uses a fixed-size buffer for root numbers. The DOM reader accepts longer decimals.
                    const auto raw = value.raw_json().value();
                    if (!value.at_end()) {
                        throw simdjson::simdjson_error{simdjson::TRAILING_CONTENT};
                    }
                    simdjson::dom::parser parser;
                    // The token borrows SimdjsonInput's padded buffer, including when it starts after whitespace.
                    handler
                        .Double(parser.parse(raw.data(), raw.size(), /*realloc_if_needed=*/false).get_double().value());
                    return;
                }
            }
            const auto number_value = std::move(number).value();
            switch (number_value.get_number_type()) {
                case simdjson::ondemand::number_type::signed_integer:
                    if (is_negative) {
                        handler.Int64(number_value.get_int64());
                    } else {
                        handler.Uint64(static_cast<std::uint64_t>(number_value.get_int64()));
                    }
                    return;
                case simdjson::ondemand::number_type::unsigned_integer:
                    handler.Uint64(number_value.get_uint64());
                    return;
                case simdjson::ondemand::number_type::floating_point_number:
                    if constexpr (Mode == SimdjsonMode::kFromString) {
                        // RapidJSON applies additional limits to the exponent even when the value fits in a double.
                        if (token.find('e') != std::string_view::npos || token.find('E') != std::string_view::npos) {
                            throw simdjson::simdjson_error{simdjson::NUMBER_ERROR};
                        }
                    }
                    handler.Double(number_value.get_double());
                    return;
                case simdjson::ondemand::number_type::big_integer:
                    throw simdjson::simdjson_error{simdjson::BIGINT_ERROR};
            }
            UINVARIANT(false, "Unknown simdjson number type");
        }
        case simdjson::ondemand::json_type::string: {
            const auto text = value.get_string().value();
            handler.String(text.data(), text.size(), true);
            return;
        }
        case simdjson::ondemand::json_type::boolean: {
            handler.Bool(value.get_bool().value());
            return;
        }
        case simdjson::ondemand::json_type::null:
            impl::EmitSimdjsonNull(value, handler);
            return;
        case simdjson::ondemand::json_type::unknown:
            throw simdjson::simdjson_error{simdjson::TAPE_ERROR};
    }
}

}  // namespace formats::json::impl

USERVER_NAMESPACE_END
