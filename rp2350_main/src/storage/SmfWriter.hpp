#pragma once

#include <cstddef>
#include <cstdint>
#include "SysExRecorder.hpp"

namespace arranger::storage {

/**
 * @brief Optional SMF Format 0 writer (500 PPQN @ 120 BPM => 1 tick = 1 ms)
 *        for exporting captured SysEx dumps with exact original inter-packet pauses.
 */
class SmfWriter {
public:
    /**
     * @brief Encodes a 28-bit MIDI Variable Length Quantity (VLQ).
     * @return Number of bytes written (1..4).
     */
    static std::size_t encode_vlq(uint32_t value, uint8_t out_bytes[4]) noexcept {
        uint8_t tmp[4]{};
        std::size_t count = 0;
        tmp[count++] = static_cast<uint8_t>(value & 0x7Fu);
        value >>= 7u;
        while (value > 0u && count < 4u) {
            tmp[count++] = static_cast<uint8_t>((value & 0x7Fu) | 0x80u);
            value >>= 7u;
        }
        for (std::size_t i = 0; i < count; ++i) {
            out_bytes[i] = tmp[count - 1u - i];
        }
        return count;
    }
};

} // namespace arranger::storage
