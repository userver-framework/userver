#include <userver/chaotic/openapi/parameters_read.hpp>

#include <stdexcept>

USERVER_NAMESPACE_BEGIN

namespace chaotic::openapi {

std::string ParseParameter(std::string&& str_value, parse::To<std::string>) { return std::move(str_value); }

bool ParseParameter(std::string&& str_value, parse::To<bool>) {
    if (str_value == "true") {
        return true;
    }
    if (str_value == "false") {
        return false;
    }
    throw std::runtime_error("Unknown bool value: " + str_value);
}

double ParseParameter(std::string&& str_value, parse::To<double>) { return utils::FromString<double>(str_value); }

}  // namespace chaotic::openapi

USERVER_NAMESPACE_END
