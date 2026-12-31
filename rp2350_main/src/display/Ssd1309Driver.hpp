#pragma once

#include <array>
#include <cstdint>
#include "DisplayBusSpi.hpp"
#include "OledFramebuffer.hpp"

namespace arranger::display {

/**
 * @brief SSD1309 2.42" 128x64 monochrome OLED controller driver over SPI0.
 *
 * Uses Page Addressing Mode (0x20, 0x02) for page-by-page flushing and omits the
 * SSD1306-only internal charge pump command (0x8D) because 2.42" SSD1309 panels use
 * an external boost supply from +3V3_PERIPH.
 */
class Ssd1309Driver {
public:
    static constexpr uint8_t kDefaultContrast = 0xCFu;

    /**
     * @brief Initializes SPI0, pulses hardware RES, configures SSD1309, clears GDDRAM,
     *        and turns the display ON.
     * @param contrast Initial contrast value (0x00..0xFF, default 0xCF).
     * @param col_offset Optional horizontal column offset (0 for SSD1309).
     */
    void init(uint8_t contrast = kDefaultContrast, uint8_t col_offset = 0u) noexcept {
        col_offset_ = col_offset;
        contrast_ = contrast;
        inverted_ = false;
        flipped_ = false;

        bus_.init();
        bus_.reset();

        const std::array<uint8_t, 25> init_seq = {
            0xFDu, 0x12u, // Unlock OLED driver IC command interface
            0xAEu,        // Display OFF (sleep mode)
            0xD5u, 0x80u, // Clock divide ratio / oscillator frequency (datasheet default)
            0xA8u, 0x3Fu, // Multiplex ratio: 1/64 duty
            0xD3u, 0x00u, // Display offset: 0
            0x40u,        // Display start line: 0
            0x20u, 0x02u, // Memory addressing mode: Page Addressing Mode
            0xA1u,        // Segment re-map: column 127 mapped to SEG0
            0xC8u,        // COM output scan direction: remapped (COM63 -> COM0)
            0xDAu, 0x12u, // COM pins hardware configuration: alternative, no L/R remap
            0x81u, contrast_, // Contrast control
            0xD9u, 0x22u, // Pre-charge period (external VCC default)
            0xDBu, 0x34u, // VCOMH deselect level (~0.78 * VCC)
            0xA4u,        // Resume to RAM content display
            0xA6u,        // Normal display (non-inverted)
            0xAFu         // Display ON
        };

        bus_.send_commands(init_seq.data(), init_seq.size());
        display_on_ = true;
    }

    /**
     * @brief Updates the OLED brightness/contrast register (0x81).
     */
    void set_contrast(uint8_t contrast) noexcept {
        contrast_ = contrast;
        const std::array<uint8_t, 2> cmd = {0x81u, contrast_};
        bus_.send_commands(cmd.data(), cmd.size());
    }

    /**
     * @brief Turns the OLED panel ON (0xAF) or OFF/sleep (0xAE) for burn-in screensaver.
     */
    void set_display_on(bool on) noexcept {
        display_on_ = on;
        bus_.send_command(on ? 0xAFu : 0xAEu);
    }

    /**
     * @brief Switches between normal (0xA6) and inverted (0xA7) pixel polarity.
     */
    void set_inverted(bool inverted) noexcept {
        inverted_ = inverted;
        bus_.send_command(inverted ? 0xA7u : 0xA6u);
    }

    /**
     * @brief Rotates the display orientation by 180 degrees.
     */
    void set_flipped(bool flip_180) noexcept {
        flipped_ = flip_180;
        const std::array<uint8_t, 2> cmd = {
            flip_180 ? static_cast<uint8_t>(0xA0u) : static_cast<uint8_t>(0xA1u),
            flip_180 ? static_cast<uint8_t>(0xC0u) : static_cast<uint8_t>(0xC8u)
        };
        bus_.send_commands(cmd.data(), cmd.size());
    }

    /**
     * @brief Streams a single 128-byte page (0..7) from @p fb into SSD1309 GDDRAM.
     */
    void flush_page(uint8_t page, const OledFramebuffer& fb) noexcept {
        if (page >= OledFramebuffer::kPageCount) {
            return;
        }
        const uint8_t* page_ptr = fb.page_data(page);
        if (page_ptr == nullptr) {
            return;
        }

        const std::array<uint8_t, 3> page_cmd = {
            static_cast<uint8_t>(0xB0u | (page & 0x07u)),
            static_cast<uint8_t>(0x00u | (col_offset_ & 0x0Fu)),
            static_cast<uint8_t>(0x10u | ((col_offset_ >> 4u) & 0x0Fu))
        };
        bus_.send_commands(page_cmd.data(), page_cmd.size());
        bus_.send_data(page_ptr, OledFramebuffer::kWidth);
    }

    /**
     * @brief Streams all 8 pages (1024 bytes) of @p fb to the OLED (~1.05 ms @ 8 MHz).
     */
    void flush(const OledFramebuffer& fb) noexcept {
        for (uint8_t page = 0u; page < OledFramebuffer::kPageCount; ++page) {
            flush_page(page, fb);
        }
    }

    bool is_display_on() const noexcept { return display_on_; }
    bool is_inverted() const noexcept { return inverted_; }
    bool is_flipped() const noexcept { return flipped_; }
    uint8_t contrast() const noexcept { return contrast_; }

    DisplayBusSpi& bus() noexcept { return bus_; }
    const DisplayBusSpi& bus() const noexcept { return bus_; }

private:
    DisplayBusSpi bus_{};
    uint8_t col_offset_ = 0u;
    uint8_t contrast_ = kDefaultContrast;
    bool display_on_ = false;
    bool inverted_ = false;
    bool flipped_ = false;
};

} // namespace arranger::display
