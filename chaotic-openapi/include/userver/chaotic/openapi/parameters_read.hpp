#pragma once

#include <concepts>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include <userver/chaotic/convert.hpp>
#include <userver/chaotic/openapi/parameters.hpp>
#include <userver/server/handlers/exceptions.hpp>
#include <userver/server/http/http_request.hpp>
#include <userver/utils/from_string.hpp>
#include <userver/utils/text_light.hpp>

USERVER_NAMESPACE_BEGIN

namespace chaotic::openapi {

/// @brief ADL tag for `ParseRequest(HttpRequest, To<Request>)`.
///
/// Adding `To<Request>` as a second argument makes ADL search the namespace
/// of `Request` (the handler's namespace), where `ParseRequest` is defined.
template <typename T>
struct To {};

/*
 * All parameters are parsed according to the following pipeline:
 *
 *   [easy] -> str -> raw -> user
 *
 * Where:
 *  - [easy] is curl easy handler
 *  - str is `string` or `vector of strings`
 *  - raw is one of JSON Schema types (e.g. boolean, integer or string)
 *  - user is a type shown to the user (x-usrv-cpp-type value or same as raw)
 *
 */

template <In kIn>
auto GetParameter(std::string_view name, const USERVER_NAMESPACE::server::http::HttpRequest& source) {
    if constexpr (kIn == In::kPath) {
        return source.GetPathArg(name);
    } else if constexpr (kIn == In::kCookie) {
        return source.GetCookie(std::string{name});
    } else if constexpr (kIn == In::kHeader) {
        return source.GetHeader(name);
    } else if constexpr (kIn == In::kQuery) {
        return source.GetArg(name);
    } else {
        static_assert(kIn == In::kQueryExplode, "Unknown 'In'");
        return source.GetArgVector(name);
    }
}

/// Returns true if the parameter is present in the request.
///
/// NOTE: for headers and cookies, an explicitly-provided empty value ("") is
/// indistinguishable from an absent one and is treated as absent.
template <In kIn>
bool IsParameterPresent(std::string_view name, const USERVER_NAMESPACE::server::http::HttpRequest& source) {
    if constexpr (kIn == In::kPath) {
        return true;  // routing guarantees path parameters are always present
    } else if constexpr (kIn == In::kQuery) {
        return source.HasArg(name);
    } else if constexpr (kIn == In::kQueryExplode) {
        return !source.GetArgVector(name).empty();
    } else if constexpr (kIn == In::kHeader) {
        return source.HasHeader(name);
    } else {
        static_assert(kIn == In::kCookie, "Unknown 'In'");
        return source.HasCookie(std::string{name});
    }
}

namespace parse {
template <typename T>
struct To {};
}  // namespace parse

template <std::integral T>
T ParseParameter(std::string&& s, parse::To<T>) {
    return utils::FromString<T>(s);
}

template <typename T>
requires std::is_enum_v<T>
T ParseParameter(std::string&& s, parse::To<T>) {
    return Convert(std::string_view{s}, chaotic::convert::To<T>{});
}

std::string ParseParameter(std::string&& str_value, parse::To<std::string>);

bool ParseParameter(std::string&& str_value, parse::To<bool>);

double ParseParameter(std::string&& str_value, parse::To<double>);

template <typename Parameter>
struct ParameterParser {
    static std::string Parse(typename Parameter::RawType&& t) {
        static_assert(!sizeof(t), "Cannot find `ParameterParser`");
        return {};
    }
};

template <typename RawType, typename UserType, typename FormatType>
struct ParameterParser<TrivialParameterBase<RawType, UserType, FormatType>> {
    static UserType Parse(std::string&& str_value) {
        return impl::RawToUser<TrivialParameterBase<RawType, UserType, FormatType>>(
            openapi::ParseParameter(std::move(str_value), parse::To<RawType>())
        );
    }
};

template <
    In kIn,
    char Delimiter,
    typename RawType,
    typename UserItemType,
    typename FormatType,
    typename ContainerType,
    typename UserType>
struct ParameterParser<ArrayParameterBase<kIn, Delimiter, RawType, UserItemType, FormatType, ContainerType, UserType>> {
    static UserType Parse(std::string&& str_value) {
        openapi::ParameterParser<TrivialParameterBase<RawType, UserItemType, FormatType>> parser;
        constexpr char kDelimiter = Delimiter;
        const auto parts = utils::text::SplitIntoStringViewVector(str_value, std::string_view{&kDelimiter, 1});

        ContainerType result;
        for (const auto part : parts) {
            result.insert(result.end(), parser.Parse(std::string{part}));
        }
        return impl::ConvertIfNeeded<UserType>(std::move(result));
    }
};

template <
    char Delimiter,
    typename RawType,
    typename UserItemType,
    typename FormatType,
    typename ContainerType,
    typename UserType>
struct ParameterParser<
    ArrayParameterBase<In::kQueryExplode, Delimiter, RawType, UserItemType, FormatType, ContainerType, UserType>> {
    static UserType Parse(std::vector<std::string>&& str_value) {
        openapi::ParameterParser<TrivialParameterBase<RawType, UserItemType, FormatType>> parser;

        ContainerType result;
        for (auto&& str_item : str_value) {
            result.insert(result.end(), parser.Parse(std::move(str_item)));
        }
        return impl::ConvertIfNeeded<UserType>(std::move(result));
    }
};

/// Reads a required parameter. Throws USERVER_NAMESPACE::server::handlers::ClientError if the
/// parameter is absent from the request.
template <typename Parameter>
typename Parameter::Base::UserType ReadParameter(const USERVER_NAMESPACE::server::http::HttpRequest& source) {
    if (!openapi::IsParameterPresent<Parameter::kIn>(Parameter::kName, source)) {
        throw USERVER_NAMESPACE::server::handlers::ClientError(USERVER_NAMESPACE::server::handlers::ExternalBody{
            fmt::format("Required parameter '{}' is missing", Parameter::kName)
        });
    }
    auto str_or_array_value = openapi::GetParameter<Parameter::kIn>(Parameter::kName, source);
    return openapi::ParameterParser<typename Parameter::Base>::Parse(std::move(str_or_array_value));
}

/// Reads an optional parameter. Returns std::nullopt if the parameter is
/// absent; returns the parsed value (even if the raw string is empty) if
/// present.
template <typename Parameter>
std::optional<typename Parameter::Base::UserType> ReadParameterOptional(
    const USERVER_NAMESPACE::server::http::HttpRequest& source
) {
    if (!openapi::IsParameterPresent<Parameter::kIn>(Parameter::kName, source)) {
        return std::nullopt;
    }
    auto str_or_array_value = openapi::GetParameter<Parameter::kIn>(Parameter::kName, source);
    return openapi::ParameterParser<typename Parameter::Base>::Parse(std::move(str_or_array_value));
}

}  // namespace chaotic::openapi

USERVER_NAMESPACE_END
