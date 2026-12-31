#pragma once

#include <cstdint>

namespace arranger::ui {

/**
 * @brief Direct GND-referenced footswitch reader (FS1-FS4) with paired chord detection.
 */
class FootswitchHandler {
public:
    void init() noexcept;
    void poll_1ms(uint8_t raw_mask) noexcept;
    bool pop_event(uint8_t& out_switch_mask, bool& out_long_hold) noexcept;
};

} // namespace arranger::ui
