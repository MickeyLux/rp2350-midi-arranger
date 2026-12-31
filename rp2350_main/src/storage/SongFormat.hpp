#pragma once

#include <cstdint>
#include "StyleFormat.hpp"

namespace arranger::storage {

/**
 * @brief Single chord/structure event inside an Arranger SongSheet.
 */
struct SongStep {
    uint16_t bar = 0;
    uint8_t beat = 0;
    uint8_t chord_root = 0;
    uint8_t chord_bass = 0;
    uint8_t chord_quality = 0;
    StyleSectionId section = StyleSectionId::MainA;
    uint8_t flags = 0; ///< Bit 0: SoloRegionStart, Bit 1: SoloRegionEnd, Bit 2: TriggerFill
};

/**
 * @brief Compact RAM/Flash representation of an Arranger Song (~1-2 KB).
 */
struct SongSheet {
    static constexpr uint16_t kMaxSteps = 128;

    uint32_t magic = 0x534E'4731u; ///< 'SNG1'
    uint32_t crc32 = 0;
    char title[24]{};
    uint16_t style_id = 0;
    uint16_t default_bpm = 120;
    uint16_t step_count = 0;
    SongStep steps[kMaxSteps]{};
};

} // namespace arranger::storage
