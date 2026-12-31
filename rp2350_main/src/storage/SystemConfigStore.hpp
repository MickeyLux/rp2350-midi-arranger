#pragma once

#include <cstdint>

namespace arranger::storage {

/**
 * @brief Persistent global device settings stored in a dedicated 4 KB Flash sector.
 */
struct SystemConfig {
    uint32_t magic = 0x4346'4731u; ///< 'CFG1'
    uint32_t crc32 = 0;
    uint8_t oled_contrast = 0xCF;
    uint8_t chord_split_note = 60;
    uint8_t sysex_inter_packet_delay_ms = 50;
    bool midi_soft_thru = false;
    bool external_clock_sync = false;
    bool oled_screensaver_enabled = true;
};

class SystemConfigStore {
public:
    bool load(SystemConfig& out_config) const noexcept;
    bool save(const SystemConfig& config) noexcept;
};

} // namespace arranger::storage
