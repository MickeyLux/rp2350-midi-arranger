#pragma once

#include <cstdint>

namespace arranger::midi {

/**
 * @brief Parsed inbound MIDI channel message.
 */
struct InboundMidiMessage {
    uint8_t status = 0;
    uint8_t data1 = 0;
    uint8_t data2 = 0;
    uint8_t length = 0;
};

/**
 * @brief UART0 MIDI input byte-stream parser with Running Status and SysEx routing.
 *
 * Cleanly separates interleaved system real-time messages (0xF8..0xFF) from
 * channel voice messages and raw SysEx capture streams (0xF0..0xF7).
 */
class UartMidiIn {
public:
    void init() noexcept;
    void set_sysex_capture_enabled(bool enabled) noexcept { sysex_capture_ = enabled; }
    void set_soft_thru_enabled(bool enabled) noexcept { soft_thru_ = enabled; }

    /**
     * @brief Feeds one received UART byte into the MIDI state machine.
     * @param byte Raw MIDI byte.
     * @param[out] out_msg Populated when a complete channel message is parsed.
     * @return true if out_msg contains a newly completed channel message.
     */
    bool feed_byte(uint8_t byte, InboundMidiMessage& out_msg) noexcept;

private:
    bool sysex_capture_ = false;
    bool soft_thru_ = false;
    bool in_sysex_ = false;
    uint8_t running_status_ = 0;
    uint8_t expected_data_bytes_ = 0;
    uint8_t data_index_ = 0;
    uint8_t data_buf_[2]{};
};

} // namespace arranger::midi
