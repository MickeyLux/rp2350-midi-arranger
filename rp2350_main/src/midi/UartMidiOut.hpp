#pragma once

#include <cstddef>
#include <cstdint>
#include "config/BoardConfig.hpp"
#include "LockFreeRingBuffer.hpp"

#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
#include "hardware/gpio.h"
#include "hardware/uart.h"
#endif

namespace arranger::midi {

/**
 * @brief Priority-aware UART0 MIDI transmitter for RP2350 (31250 baud, 8N1).
 *
 * Separates real-time system messages (0xF8 MIDI Clock, 0xFA Start, 0xFB Continue,
 * 0xFC Stop) from channel messages and SysEx streams so note bursts never jitter
 * clock pulses. Applies MIDI Running Status on channel messages for lower bus latency.
 */
class UartMidiOut {
public:
    using Main = config::BoardConfig::Mainboard;

    void init() noexcept {
        realtime_queue_.clear();
        normal_queue_.clear();
        running_status_ = 0u;
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        uart_init(uart_inst(), Main::kMidiBaudRate);
        uart_set_format(uart_inst(), 8u, 1u, UART_PARITY_NONE);
        uart_set_hw_flow(uart_inst(), false, false);
        uart_set_fifo_enabled(uart_inst(), true);
        gpio_set_function(Main::kMidiTxPin, GPIO_FUNC_UART);
#else
        host_tx_queue_.clear();
#endif
    }

    /**
     * @brief Queues a single-byte System Real-Time message (0xF8..0xFF) at highest priority.
     */
    bool send_realtime(uint8_t byte) noexcept {
        if (byte < 0xF8u) {
            return false;
        }
        return realtime_queue_.push(MidiByte{byte});
    }

    /**
     * @brief Queues a 1-, 2-, or 3-byte MIDI channel or system common message.
     */
    bool send_message(
        uint8_t status,
        uint8_t data1 = 0u,
        uint8_t data2 = 0u,
        uint8_t length = 3u) noexcept {
        if (length == 0u || length > 3u) {
            return false;
        }
        if (status >= 0xF8u) {
            return send_realtime(status);
        }

        const bool is_channel = (status >= 0x80u && status <= 0xEFu);
        const bool emit_status = !is_channel || (status != running_status_);
        if (is_channel) {
            running_status_ = status;
        } else {
            // System Common / SysEx cancels MIDI Running Status.
            running_status_ = 0u;
        }

        if (emit_status) {
            if (!normal_queue_.push(MidiByte{status})) {
                running_status_ = 0u;
                return false;
            }
        }
        if (length >= 2u) {
            if (!normal_queue_.push(MidiByte{static_cast<uint8_t>(data1 & 0x7Fu)})) {
                running_status_ = 0u;
                return false;
            }
        }
        if (length == 3u) {
            if (!normal_queue_.push(MidiByte{static_cast<uint8_t>(data2 & 0x7Fu)})) {
                running_status_ = 0u;
                return false;
            }
        }
        return true;
    }

    /**
     * @brief Queues raw SysEx bytes (invalidating Running Status).
     */
    bool send_sysex_bytes(const uint8_t* data, std::size_t length) noexcept {
        if (data == nullptr && length > 0u) {
            return false;
        }
        running_status_ = 0u;
        for (std::size_t i = 0; i < length; ++i) {
            if (!normal_queue_.push(MidiByte{data[i]})) {
                return false;
            }
        }
        return true;
    }

    /**
     * @brief Resets cached Running Status (e.g. after transport stop or panic).
     */
    void reset_running_status() noexcept { running_status_ = 0u; }

    /**
     * @brief Drains queued MIDI bytes into UART0 TX FIFO, prioritizing real-time bytes first.
     */
    void flush(uint32_t max_bytes = 64u) noexcept {
        uint32_t sent = 0u;
        while (sent < max_bytes) {
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
            if (!uart_is_writable(uart_inst())) {
                break;
            }
#endif
            MidiByte b{};
            if (realtime_queue_.pop(b)) {
                emit_wire_byte(b.value);
                ++sent;
                continue;
            }
            if (normal_queue_.pop(b)) {
                emit_wire_byte(b.value);
                ++sent;
                continue;
            }
            break;
        }
    }

#if !(defined(PICO_ON_DEVICE) && PICO_ON_DEVICE)
    bool pop_host_tx_byte(uint8_t& out_byte) noexcept {
        MidiByte b{};
        if (!host_tx_queue_.pop(b)) {
            return false;
        }
        out_byte = b.value;
        return true;
    }

    void clear_host_tx() noexcept { host_tx_queue_.clear(); }
#endif

private:
    struct MidiByte {
        uint8_t value = 0u;
    };

#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
    static uart_inst_t* uart_inst() noexcept {
        if constexpr (Main::kMidiUartIndex == 0u) {
            return uart0;
        } else {
            return uart1;
        }
    }
#endif

    void emit_wire_byte(uint8_t byte) noexcept {
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        uart_putc_raw(uart_inst(), static_cast<char>(byte));
#else
        (void)host_tx_queue_.push(MidiByte{byte});
#endif
    }

    LockFreeRingBuffer<MidiByte, 128> realtime_queue_{};
    LockFreeRingBuffer<MidiByte, 512> normal_queue_{};
#if !(defined(PICO_ON_DEVICE) && PICO_ON_DEVICE)
    LockFreeRingBuffer<MidiByte, 1024> host_tx_queue_{};
#endif
    uint8_t running_status_ = 0u;
};

} // namespace arranger::midi
