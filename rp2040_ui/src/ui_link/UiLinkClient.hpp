#pragma once

#include <cstdint>
#include "protocol/UiProtocol.hpp"

namespace arranger::ui {

/**
 * @brief RP2040 UART0 client transmitting debounced UI events and receiving LED masks.
 */
class UiLinkClient {
public:
    void init() noexcept;
    void send_frame(const protocol::UiFrame& frame) noexcept;
    bool poll_frame(protocol::UiFrame& out_frame) noexcept;
};

} // namespace arranger::ui
