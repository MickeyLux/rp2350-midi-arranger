#pragma once

#include <cstddef>
#include <cstdint>
#include "midi/UartMidiOut.hpp"

namespace arranger::storage {

/**
 * @brief Transmits .syx dumps packet-by-packet with configurable inter-packet delay
 *        for older hardware synthesizers and effects processors.
 */
class SysExPlayer {
public:
    void set_inter_packet_delay_ms(uint16_t delay_ms) noexcept { inter_packet_delay_ms_ = delay_ms; }
    void start(const uint8_t* data, std::size_t length) noexcept;
    void poll(uint32_t now_ms, midi::UartMidiOut& midi_out) noexcept;
    bool is_busy() const noexcept { return busy_; }

private:
    const uint8_t* data_ = nullptr;
    std::size_t length_ = 0;
    std::size_t cursor_ = 0;
    uint16_t inter_packet_delay_ms_ = 50;
    uint32_t next_send_ms_ = 0;
    bool busy_ = false;
};

} // namespace arranger::storage
