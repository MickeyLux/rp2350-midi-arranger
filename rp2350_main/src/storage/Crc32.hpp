#pragma once

#include <cstddef>
#include <cstdint>

namespace arranger::storage {

/**
 * @brief Standard IEEE 802.3 CRC-32 helper for Flash style and config integrity.
 */
constexpr uint32_t compute_crc32(const uint8_t* data, std::size_t length) noexcept {
    uint32_t crc = 0xFFFF'FFFFu;
    for (std::size_t i = 0; i < length; ++i) {
        crc ^= data[i];
        for (uint8_t bit = 0; bit < 8u; ++bit) {
            const uint32_t mask = static_cast<uint32_t>(-(static_cast<int32_t>(crc & 1u)));
            crc = (crc >> 1u) ^ (0xEDB8'8320u & mask);
        }
    }
    return ~crc;
}

} // namespace arranger::storage
