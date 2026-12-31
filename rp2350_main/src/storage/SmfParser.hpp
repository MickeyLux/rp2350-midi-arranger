#pragma once

#include <cstddef>
#include <cstdint>

namespace arranger::storage {

/**
 * @brief Shared Standard MIDI File (Format 0/1) parser used by both
 *        YamahaStyParser (.sty) and linear SMF (.mid) playback.
 */
class SmfParser {
public:
    struct Header {
        uint16_t format = 0;
        uint16_t track_count = 0;
        uint16_t division_ppqn = 480;
    };

    bool parse_header(const uint8_t* data, std::size_t size, Header& out_header) const noexcept;
};

} // namespace arranger::storage
