#pragma once

#include <cstdint>

namespace arranger::ui {

/**
 * @brief SPI0 driver sharing SCK across 1x 74HC595N (8 LEDs) and 2x 74HC165N (16 buttons).
 */
class ShiftRegisterBus {
public:
    void init() noexcept;

    /**
     * @brief Latches and shifts in all 16 panel buttons while shifting out 8 LED states.
     * @param led_mask Bitmask for the 8 diffused 3mm performance LEDs.
     * @return 16-bit active-high bitmask of currently pressed panel buttons.
     */
    uint16_t transfer(uint8_t led_mask) noexcept;
};

} // namespace arranger::ui
