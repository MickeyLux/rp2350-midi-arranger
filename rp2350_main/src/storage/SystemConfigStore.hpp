#pragma once

#include <cstdint>

namespace arranger::storage {

/**
 * @brief Persistent global device settings stored in a dedicated 4 KB Flash sector.
 */
struct SystemConfig {
    uint32_t magic = 0x4346'4731u; ///< 'CFG1'
    uint32_t crc32 = 0u;
    uint8_t oled_contrast = 0xCFu;
    uint8_t chord_input_channel = 0u; ///< 0..15 (Ch 1..16) or 0xFF for Omni.
    uint8_t chord_split_note = 59u;   ///< B3 default StyleDrive split (<= B3 chord, >= C4 synth).
    uint8_t sysex_inter_packet_delay_ms = 50u;
    bool midi_soft_thru = true;       ///< StyleDrive routing: upper split zone passes through to Synth.
    bool chord_easy_mode = false;     ///< False = Fingered (2+ notes), True = Easy (1-finger Major + Fingered).
    bool external_clock_sync = false;
    bool oled_screensaver_enabled = true;
};

class SystemConfigStore {
public:
    bool load(SystemConfig& out_config) const noexcept;
    bool save(const SystemConfig& config) noexcept;
};

} // namespace arranger::storage
