#pragma once

#include <stdexcept>
#include <utility>
#include <variant>
#include <vector>

#include <userver/chaotic/convert/to.hpp>

namespace my {

struct RecursiveArrayItem {
    explicit RecursiveArrayItem(int number)
        : value(number)
    {}

    // The implicit conversion makes an entire vector a valid initializer_list element.
    RecursiveArrayItem(std::vector<RecursiveArrayItem> items)
        : value(std::move(items))
    {}

    bool operator==(const RecursiveArrayItem&) const = default;

    std::variant<int, std::vector<RecursiveArrayItem>> value;
};

inline RecursiveArrayItem Convert(int number, USERVER_NAMESPACE::chaotic::convert::To<RecursiveArrayItem>) {
    if (number < 0) {
        throw std::invalid_argument("negative array item");
    }
    return RecursiveArrayItem{number};
}

inline int Convert(const RecursiveArrayItem& item, USERVER_NAMESPACE::chaotic::convert::To<int>) {
    return std::get<int>(item.value);
}

}  // namespace my
