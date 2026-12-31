#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace arranger::display {

/**
 * @brief 128x64 monochrome framebuffer with SSD1309 contrast (0x81) & screensaver (0xAE).
 */
class OledFramebuffer {
public:
    static constexpr uint8_t kWidth = 128;
    static constexpr uint8_t kHeight = 64;
    static constexpr std::size_t kBufferBytes = (kWidth * kHeight) / 8u;

    void clear() noexcept { pixels_.fill(0x00u); }
    void set_pixel(uint8_t x, uint8_t y, bool on) noexcept;
    const uint8_t* data() const noexcept { return pixels_.data(); }

private:
    std::array<uint8_t, kBufferBytes> pixels_{};
};

} // namespace arranger::display
