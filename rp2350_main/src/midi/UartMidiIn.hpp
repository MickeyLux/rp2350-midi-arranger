#pragma once

#include <cstdint>
#include "config/BoardConfig.hpp"
#include "LockFreeRingBuffer.hpp"

#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
#include "hardware/gpio.h"
#include "hardware/uart.h"
#endif

namespace arranger::midi {

/**
 * @brief Parsed inbound MIDI channel message.
 */
struct InboundMidiMessage {
    uint8_t status = 0u;
    uint8_t data1 = 0u;
    uint8_t data2 = 0u;
    uint8_t length = 0u;
};

/**
 * @brief UART0 MIDI input byte-stream parser with Running Status and SysEx routing.
 *
 * Cleanly separates interleaved system real-time messages (0xF8..0xFF) from
 * channel voice messages and raw SysEx capture streams (0xF0..0xF7).
 */
class UartMidiIn {
public:
    using Main = config::BoardConfig::Mainboard;

    void init() noexcept {
        in_sysex_ = false;
        running_status_ = 0u;
        expected_data_bytes_ = 0u;
        data_index_ = 0u;
        realtime_rx_.clear();
        sysex_rx_.clear();
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        uart_init(uart_inst(), Main::kMidiBaudRate);
        uart_set_format(uart_inst(), 8u, 1u, UART_PARITY_NONE);
        uart_set_hw_flow(uart_inst(), false, false);
        uart_set_fifo_enabled(uart_inst(), true);
        gpio_set_function(Main::kMidiRxPin, GPIO_FUNC_UART);
#endif
    }

    void set_sysex_capture_enabled(bool enabled) noexcept { sysex_capture_ = enabled; }
    void set_soft_thru_enabled(bool enabled) noexcept { soft_thru_ = enabled; }
    bool soft_thru_enabled() const noexcept { return soft_thru_; }
    bool sysex_capture_enabled() const noexcept { return sysex_capture_; }

    /**
     * @brief Polls UART0 RX FIFO on device until a complete channel message is parsed.
     */
    bool poll_message(InboundMidiMessage& out_msg) noexcept {
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        while (uart_is_readable(uart_inst())) {
            const uint8_t byte = static_cast<uint8_t>(uart_getc(uart_inst()));
            if (feed_byte(byte, out_msg)) {
                return true;
            }
        }
        return false;
#else
        (void)out_msg;
        return false;
#endif
    }

    /**
     * @brief Feeds one received UART byte into the MIDI state machine.
     * @param byte Raw MIDI byte.
     * @param[out] out_msg Populated when a complete channel message is parsed.
     * @return true if out_msg contains a newly completed channel message.
     */
    bool feed_byte(uint8_t byte, InboundMidiMessage& out_msg) noexcept {
        // System Real-Time (0xF8..0xFF): single byte, never disturbs running status or SysEx.
        if (byte >= 0xF8u) {
            (void)realtime_rx_.push(byte);
            return false;
        }

        // SysEx start / end handling
        if (byte == 0xF0u) {
            running_status_ = 0u;
            expected_data_bytes_ = 0u;
            data_index_ = 0u;
            in_sysex_ = true;
            if (sysex_capture_) {
                (void)sysex_rx_.push(byte);
            }
            return false;
        }

        if (byte == 0xF7u) {
            if (in_sysex_ && sysex_capture_) {
                (void)sysex_rx_.push(byte);
            }
            in_sysex_ = false;
            running_status_ = 0u;
            expected_data_bytes_ = 0u;
            data_index_ = 0u;
            return false;
        }

        // Status byte (0x80..0xF6)
        if ((byte & 0x80u) != 0u) {
            // Any non-realtime status byte terminates an open SysEx message per MIDI spec.
            in_sysex_ = false;
            data_index_ = 0u;

            if (byte >= 0xF0u) {
                // System Common (0xF1..0xF6) clears running status.
                running_status_ = 0u;
                expected_data_bytes_ = 0u;
                return false;
            }

            running_status_ = byte;
            const uint8_t hi = static_cast<uint8_t>(byte & 0xF0u);
            expected_data_bytes_ = (hi == 0xC0u || hi == 0xD0u) ? 1u : 2u;
            return false;
        }

        // Data byte (0x00..0x7F)
        if (in_sysex_) {
            if (sysex_capture_) {
                (void)sysex_rx_.push(byte);
            }
            return false;
        }

        if (running_status_ == 0u || expected_data_bytes_ == 0u) {
            return false;
        }

        data_buf_[data_index_++] = byte;
        if (data_index_ >= expected_data_bytes_) {
            out_msg.status = running_status_;
            out_msg.data1 = data_buf_[0];
            out_msg.data2 = (expected_data_bytes_ == 2u) ? data_buf_[1] : 0u;
            out_msg.length = static_cast<uint8_t>(1u + expected_data_bytes_);
            data_index_ = 0u;
            return true;
        }
        return false;
    }

    /** @brief Pops a received System Real-Time byte (0xF8..0xFF), e.g. external MIDI Clock. */
    bool pop_realtime(uint8_t& out_byte) noexcept { return realtime_rx_.pop(out_byte); }

    /** @brief Pops a captured SysEx byte when sysex_capture_enabled() is true. */
    bool pop_sysex_byte(uint8_t& out_byte) noexcept { return sysex_rx_.pop(out_byte); }

private:
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
    static uart_inst_t* uart_inst() noexcept {
        if constexpr (Main::kMidiUartIndex == 0u) {
            return uart0;
        } else {
            return uart1;
        }
    }
#endif

    bool sysex_capture_ = false;
    bool soft_thru_ = false;
    bool in_sysex_ = false;
    uint8_t running_status_ = 0u;
    uint8_t expected_data_bytes_ = 0u;
    uint8_t data_index_ = 0u;
    uint8_t data_buf_[2]{};
    LockFreeRingBuffer<uint8_t, 64> realtime_rx_{};
    LockFreeRingBuffer<uint8_t, 256> sysex_rx_{};
};

} // namespace arranger::midi
