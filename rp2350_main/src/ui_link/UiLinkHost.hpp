#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include "config/BoardConfig.hpp"
#include "protocol/UiProtocol.hpp"

#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
#include "hardware/gpio.h"
#include "hardware/uart.h"
#endif

namespace arranger::ui_link {

/**
 * @brief RP2350 UART1 host receiving button/encoder/footswitch frames and driving UI LEDs.
 *
 * Uses UART1 (GP8 TX -> RP2040 GP1, GP9 RX <- RP2040 GP0) at 230400 baud, 8N1.
 */
class UiLinkHost {
public:
    using Board = config::BoardConfig;
    using Main = config::BoardConfig::Mainboard;

    /**
     * @brief Initializes UART1 (230400 8N1) and resets the binary frame parser.
     */
    void init() noexcept {
        parser_.reset();
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        uart_init(uart_inst(), Board::kUiLinkBaudRate);
        uart_set_format(uart_inst(), 8u, 1u, UART_PARITY_NONE);
        uart_set_hw_flow(uart_inst(), false, false);
        uart_set_fifo_enabled(uart_inst(), true);
        gpio_set_function(Main::kUiLinkTxPin, GPIO_FUNC_UART);
        gpio_set_function(Main::kUiLinkRxPin, GPIO_FUNC_UART);
#else
        clear_host_buffers();
#endif
    }

    /**
     * @brief Encodes and transmits a binary protocol frame over UART1.
     */
    void send_frame(const protocol::UiFrame& frame) noexcept {
        std::array<uint8_t, protocol::UiFrameSpec::kMaxWireBytes> wire{};
        const std::size_t wire_len = protocol::encode_frame(frame, wire);
        if (wire_len == 0u) {
            return;
        }
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        uart_write_blocking(uart_inst(), wire.data(), wire_len);
#else
        for (std::size_t i = 0; i < wire_len; ++i) {
            push_tx_byte(wire[i]);
        }
#endif
    }

    /**
     * @brief Non-blocking poll for the next complete, CRC-verified frame from RP2040.
     * @param[out] out_frame Decoded frame if this call returns true.
     * @return True when a complete valid frame was decoded.
     */
    bool poll_frame(protocol::UiFrame& out_frame) noexcept {
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        while (uart_is_readable(uart_inst())) {
            const uint8_t byte = static_cast<uint8_t>(uart_getc(uart_inst()));
            if (parser_.feed(byte, out_frame)) {
                return true;
            }
        }
        return false;
#else
        uint8_t byte = 0u;
        while (pop_rx_byte(byte)) {
            if (parser_.feed(byte, out_frame)) {
                return true;
            }
        }
        return false;
#endif
    }

    /**
     * @brief Sends an 8-bit LED steady/blink mask to the RP2040 UI controller.
     */
    void send_led_mask(uint8_t led_mask, uint8_t blink_mask = 0u) noexcept {
        send_frame(protocol::make_set_leds_frame(led_mask, blink_mask));
    }

    /**
     * @brief Requests an immediate full switch-state snapshot (Heartbeat) from RP2040.
     */
    void request_sync() noexcept {
        send_frame(protocol::make_request_sync_frame());
    }

    uint32_t crc_errors() const noexcept { return parser_.crc_errors(); }
    uint32_t framing_errors() const noexcept { return parser_.framing_errors(); }

#if !(defined(PICO_ON_DEVICE) && PICO_ON_DEVICE)
    static constexpr std::size_t kHostBufCapacity = 256u;

    void clear_host_buffers() noexcept {
        tx_head_ = tx_tail_ = tx_count_ = 0u;
        rx_head_ = rx_tail_ = rx_count_ = 0u;
    }

    bool inject_rx_byte(uint8_t byte) noexcept {
        if (rx_count_ >= kHostBufCapacity) {
            return false;
        }
        rx_buf_[rx_head_] = byte;
        rx_head_ = (rx_head_ + 1u) % kHostBufCapacity;
        ++rx_count_;
        return true;
    }

    std::size_t inject_rx_bytes(const uint8_t* data, std::size_t length) noexcept {
        std::size_t written = 0u;
        for (std::size_t i = 0; i < length; ++i) {
            if (!inject_rx_byte(data[i])) {
                break;
            }
            ++written;
        }
        return written;
    }

    bool pop_tx_byte(uint8_t& out_byte) noexcept {
        if (tx_count_ == 0u) {
            return false;
        }
        out_byte = tx_buf_[tx_tail_];
        tx_tail_ = (tx_tail_ + 1u) % kHostBufCapacity;
        --tx_count_;
        return true;
    }

    std::size_t drain_tx_bytes(uint8_t* out_buf, std::size_t max_len) noexcept {
        std::size_t count = 0u;
        while (count < max_len && pop_tx_byte(out_buf[count])) {
            ++count;
        }
        return count;
    }

    std::size_t tx_available() const noexcept { return tx_count_; }
    std::size_t rx_available() const noexcept { return rx_count_; }
#endif

private:
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
    static uart_inst_t* uart_inst() noexcept {
        if constexpr (Main::kUiLinkUartIndex == 0u) {
            return uart0;
        } else {
            return uart1;
        }
    }
#else
    void push_tx_byte(uint8_t byte) noexcept {
        if (tx_count_ >= kHostBufCapacity) {
            return;
        }
        tx_buf_[tx_head_] = byte;
        tx_head_ = (tx_head_ + 1u) % kHostBufCapacity;
        ++tx_count_;
    }

    bool pop_rx_byte(uint8_t& out_byte) noexcept {
        if (rx_count_ == 0u) {
            return false;
        }
        out_byte = rx_buf_[rx_tail_];
        rx_tail_ = (rx_tail_ + 1u) % kHostBufCapacity;
        --rx_count_;
        return true;
    }

    std::array<uint8_t, kHostBufCapacity> tx_buf_{};
    std::size_t tx_head_ = 0u;
    std::size_t tx_tail_ = 0u;
    std::size_t tx_count_ = 0u;

    std::array<uint8_t, kHostBufCapacity> rx_buf_{};
    std::size_t rx_head_ = 0u;
    std::size_t rx_tail_ = 0u;
    std::size_t rx_count_ = 0u;
#endif

    protocol::UiFrameParser parser_{};
};

} // namespace arranger::ui_link
