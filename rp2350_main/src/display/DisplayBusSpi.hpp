#pragma once

#include <cstddef>
#include <cstdint>

namespace arranger::display {

/**
 * @brief Lightweight SPI0 TX-only bus adapter for the SSD1309 2.42" OLED.
 */
class DisplayBusSpi {
public:
    void init() noexcept;
    void reset() noexcept;
    void send_command(uint8_t cmd) noexcept;
    void send_data(const uint8_t* data, std::size_t length) noexcept;
};

} // namespace arranger::display
