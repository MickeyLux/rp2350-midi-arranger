#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace arranger::display {

/**
 * @brief 128x64 monochrome page-oriented framebuffer for the SSD1309 OLED.
 *
 * Memory layout matches SSD1309 GDDRAM pages (8 pages of 128 bytes each,
 * where bit 0 is the top pixel of the 8-pixel vertical column in a page).
 */
class OledFramebuffer {
public:
    static constexpr uint8_t kWidth = 128u;
    static constexpr uint8_t kHeight = 64u;
    static constexpr uint8_t kPageCount = kHeight / 8u;
    static constexpr std::size_t kBufferBytes =
        (static_cast<std::size_t>(kWidth) * static_cast<std::size_t>(kHeight)) / 8u;

    void clear(bool on = false) noexcept {
        pixels_.fill(on ? 0xFFu : 0x00u);
    }

    void set_pixel(uint8_t x, uint8_t y, bool on = true) noexcept {
        if (x >= kWidth || y >= kHeight) {
            return;
        }
        const std::size_t page = static_cast<std::size_t>(y >> 3u);
        const std::size_t idx = page * kWidth + static_cast<std::size_t>(x);
        const uint8_t bit = static_cast<uint8_t>(1u << (y & 0x07u));
        if (on) {
            pixels_[idx] = static_cast<uint8_t>(pixels_[idx] | bit);
        } else {
            pixels_[idx] = static_cast<uint8_t>(pixels_[idx] & static_cast<uint8_t>(~bit));
        }
    }

    bool get_pixel(uint8_t x, uint8_t y) const noexcept {
        if (x >= kWidth || y >= kHeight) {
            return false;
        }
        const std::size_t page = static_cast<std::size_t>(y >> 3u);
        const std::size_t idx = page * kWidth + static_cast<std::size_t>(x);
        const uint8_t bit = static_cast<uint8_t>(1u << (y & 0x07u));
        return (pixels_[idx] & bit) != 0u;
    }

    void draw_hline(uint8_t x, uint8_t y, uint8_t width, bool on = true) noexcept {
        if (y >= kHeight) {
            return;
        }
        for (uint8_t dx = 0u; dx < width; ++dx) {
            const uint16_t px = static_cast<uint16_t>(x) + static_cast<uint16_t>(dx);
            if (px >= kWidth) {
                break;
            }
            set_pixel(static_cast<uint8_t>(px), y, on);
        }
    }

    void draw_vline(uint8_t x, uint8_t y, uint8_t height, bool on = true) noexcept {
        if (x >= kWidth) {
            return;
        }
        for (uint8_t dy = 0u; dy < height; ++dy) {
            const uint16_t py = static_cast<uint16_t>(y) + static_cast<uint16_t>(dy);
            if (py >= kHeight) {
                break;
            }
            set_pixel(x, static_cast<uint8_t>(py), on);
        }
    }

    void draw_rect(uint8_t x, uint8_t y, uint8_t width, uint8_t height, bool on = true) noexcept {
        if (width == 0u || height == 0u) {
            return;
        }
        draw_hline(x, y, width, on);
        if (height > 1u) {
            const uint16_t bottom = static_cast<uint16_t>(y) + static_cast<uint16_t>(height - 1u);
            if (bottom < kHeight) {
                draw_hline(x, static_cast<uint8_t>(bottom), width, on);
            }
        }
        draw_vline(x, y, height, on);
        if (width > 1u) {
            const uint16_t right = static_cast<uint16_t>(x) + static_cast<uint16_t>(width - 1u);
            if (right < kWidth) {
                draw_vline(static_cast<uint8_t>(right), y, height, on);
            }
        }
    }

    void fill_rect(uint8_t x, uint8_t y, uint8_t width, uint8_t height, bool on = true) noexcept {
        for (uint8_t dy = 0u; dy < height; ++dy) {
            const uint16_t py = static_cast<uint16_t>(y) + static_cast<uint16_t>(dy);
            if (py >= kHeight) {
                break;
            }
            draw_hline(x, static_cast<uint8_t>(py), width, on);
        }
    }

    const uint8_t* data() const noexcept { return pixels_.data(); }

    const uint8_t* page_data(uint8_t page) const noexcept {
        if (page >= kPageCount) {
            return nullptr;
        }
        return &pixels_[static_cast<std::size_t>(page) * kWidth];
    }

private:
    std::array<uint8_t, kBufferBytes> pixels_{};
};

} // namespace arranger::display
