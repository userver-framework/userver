#pragma once

#include <cstddef>
#include <string>
#include <string_view>

USERVER_NAMESPACE_BEGIN

namespace compression::zstd::impl {

std::string DecompressForHttp(std::string_view compressed, std::size_t max_size);

}  // namespace compression::zstd::impl

USERVER_NAMESPACE_END
