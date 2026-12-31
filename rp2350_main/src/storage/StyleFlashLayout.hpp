#pragma once

#include <cstdint>

namespace arranger::storage {

/**
 * @brief RP2350 4 MB QSPI Flash partition layout (StyleDrive ROM + User Slots).
 *
 * All erase/program operations must occur on 4 KB sector boundaries with
 * Core 0 paused via multicore_lockout_start_blocking().
 */
struct StyleFlashLayout {
    static constexpr uint32_t kFlashTotalBytes = 4u * 1024u * 1024u;
    static constexpr uint32_t kSectorSizeBytes = 4096u;

    // 1 MB reserved for firmware + XIP factory styles (4 banks x 8 styles = 32+)
    static constexpr uint32_t kFactoryStylesOffset = 0x0010'0000u;
    static constexpr uint32_t kFactoryStylesSize   = 0x0018'0000u; ///< 1.5 MB

    // Non-volatile User Style & Song storage
    static constexpr uint32_t kUserStylesOffset    = 0x0028'0000u;
    static constexpr uint32_t kUserStylesSize      = 0x0014'0000u; ///< 1.25 MB

    // Dedicated 4 KB sector for persistent SystemConfig
    static constexpr uint32_t kSystemConfigOffset  = 0x003F'F000u;
};

} // namespace arranger::storage
