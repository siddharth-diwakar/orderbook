#pragma once

#include <cstdint>
#include <string_view>

namespace orderbook {

struct Version {
    std::uint16_t major;
    std::uint16_t minor;
    std::uint16_t patch;
};

constexpr Version kVersion{0, 1, 0};

std::string_view version_string() noexcept;

}  // namespace orderbook
