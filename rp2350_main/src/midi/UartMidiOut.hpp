#pragma once

#include <cstddef>
#include <cstdint>
#include "LockFreeRingBuffer.hpp"

namespace arranger::midi {

/**
 * @brief Priority-aware UART0 MIDI transmitter for RP2350.
 *
 * Separates real-time system messages (0xF8 MIDI Clock, 0xFA Start, 0xFC Stop)
 * from channel messages and SysEx streams so note bursts never jitter clock pulses.
 */
class UartMidiOut {
public:
    void init() noexcept;

    bool send_realtime(uint8_t byte) noexcept;
    bool send_message(uint8_t status, uint8_t data1 = 0, uint8_t data2 = 0, uint8_t length = 3) noexcept;
    bool send_sysex_bytes(const uint8_t* data, std::size_t length) noexcept;

    void flush(uint32_t max_bytes = 64) noexcept;

private:
    struct MidiByte {
        uint8_t value = 0;
    };

    LockFreeRingBuffer<MidiByte, 128> realtime_queue_{};
    LockFreeRingBuffer<MidiByte, 512> normal_queue_{};
    uint8_t running_status_ = 0;
};

} // namespace arranger::midi
