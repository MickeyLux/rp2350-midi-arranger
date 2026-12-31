#pragma once

#include <cstdint>
#include "protocol/UiProtocol.hpp"

namespace arranger::ui_link {

/**
 * @brief RP2350 UART1 host receiving button/encoder/footswitch frames and driving UI LEDs.
 */
class UiLinkHost {
public:
    void init() noexcept;
    bool poll_frame(protocol::UiFrame& out_frame) noexcept;
    void send_led_mask(uint8_t led_mask, uint8_t blink_mask = 0) noexcept;
};

} // namespace arranger::ui_link
