#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include "config/BoardConfig.hpp"

#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
#include "hardware/gpio.h"
#include "hardware/spi.h"
#include "hardware/timer.h"
#endif

namespace arranger::ui {

/**
 * @brief SPI0 driver sharing SCK across 1x 74HC595N (8 LEDs) and 2x 74HC165N (16 buttons).
 *
 * Electrical and protocol layout (BoardConfig::UiBoard):
 * - SPI0, 4 MHz, Mode 0 (CPOL=0, CPHA=0), MSB first, 2 bytes (16 clocks) per transfer.
 * - tx[0] is flushed through the single 74HC595N; tx[1] holds the 8-bit LED mask latched
 *   on the rising edge of LED_LATCH (ST_CP, GP5).
 * - BTN_LOAD (/PL, GP6, active LOW) parallel-loads both 74HC165N shift registers before
 *   the SPI transfer.
 * - rx[0] shifts in from U_SR2 (bits 8-15: Back, EditMenu, Enc0..5 Push).
 * - rx[1] shifts in from U_SR1 (bits 0-7: SyncStart..ShiftMenu).
 * - All 16 panel buttons are active-LOW with 10 kOhm pull-ups and are inverted to an
 *   active-HIGH 16-bit mask matching arranger::config::PanelButton bit indices.
 */
class ShiftRegisterBus {
public:
    using Ui = config::BoardConfig::UiBoard;

    /**
     * @brief Encodes an 8-bit LED bitmask into the 2-byte SPI TX sequence.
     *
     * Because 16 clocks are generated to read 2x 74HC165N while only 1x 74HC595N is
     * attached to MOSI, tx[0] overflows out of the 74HC595N and tx[1] stays in the
     * output shift register ready to be latched.
     */
    static constexpr std::array<uint8_t, 2> encode_tx_bytes(uint8_t led_mask) noexcept {
        return {0x00u, led_mask};
    }

    /**
     * @brief Decodes the 2 raw active-LOW bytes from 2x 74HC165N into an active-HIGH mask.
     * @param rx0_sr2 First received byte from U_SR2 (buttons 8..15, active LOW).
     * @param rx1_sr1 Second received byte from U_SR1 (buttons 0..7, active LOW).
     * @return 16-bit active-HIGH bitmask of pressed buttons (bit i == PanelButton i).
     */
    static constexpr uint16_t decode_rx_bytes(uint8_t rx0_sr2, uint8_t rx1_sr1) noexcept {
        const uint16_t raw = static_cast<uint16_t>(
            (static_cast<uint16_t>(rx0_sr2) << 8u) | static_cast<uint16_t>(rx1_sr1));
        return static_cast<uint16_t>(~raw);
    }

    /**
     * @brief Overload accepting the 2-byte SPI RX buffer directly.
     */
    static constexpr uint16_t decode_rx_bytes(const std::array<uint8_t, 2>& rx) noexcept {
        return decode_rx_bytes(rx[0], rx[1]);
    }

    /**
     * @brief Initializes SPI0 and latch/load GPIOs, and clears all panel LEDs.
     */
    void init() noexcept {
        last_led_mask_ = 0u;
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        spi_init(spi_inst(), Ui::kShiftSpiBaudHz);
        spi_set_format(spi_inst(), 8u, SPI_CPOL_0, SPI_CPHA_0, SPI_MSB_FIRST);

        gpio_set_function(Ui::kShiftSckPin, GPIO_FUNC_SPI);
        gpio_set_function(Ui::kLedDataPin, GPIO_FUNC_SPI);
        gpio_set_function(Ui::kBtnDataPin, GPIO_FUNC_SPI);

        gpio_init(Ui::kLedLatchPin);
        gpio_set_dir(Ui::kLedLatchPin, GPIO_OUT);
        gpio_put(Ui::kLedLatchPin, false);

        gpio_init(Ui::kBtnLoadPin);
        gpio_set_dir(Ui::kBtnLoadPin, GPIO_OUT);
        gpio_put(Ui::kBtnLoadPin, true);

        // Ensure deterministic LED state (all off) immediately after power-up.
        (void)transfer(0x00u);
#else
        last_tx_ = {0x00u, 0x00u};
        mock_rx_ = {0xFFu, 0xFFu};
#endif
    }

    /**
     * @brief Latches and shifts in all 16 panel buttons while shifting out 8 LED states.
     * @param led_mask Bitmask for the 8 diffused 3mm performance LEDs.
     * @return 16-bit active-HIGH bitmask of currently pressed panel buttons.
     */
    uint16_t transfer(uint8_t led_mask) noexcept {
        const std::array<uint8_t, 2> tx = encode_tx_bytes(led_mask);
        last_led_mask_ = led_mask;

#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        std::array<uint8_t, 2> rx{0xFFu, 0xFFu};

        // Parallel-load both 74HC165N inputs (/PL active LOW, >= 20 ns required).
        gpio_put(Ui::kBtnLoadPin, false);
        busy_wait_us_32(1u);
        gpio_put(Ui::kBtnLoadPin, true);
        busy_wait_us_32(1u);

        spi_write_read_blocking(spi_inst(), tx.data(), rx.data(), tx.size());

        // Latch tx[1] onto 74HC595N parallel outputs on rising edge of ST_CP.
        gpio_put(Ui::kLedLatchPin, true);
        busy_wait_us_32(1u);
        gpio_put(Ui::kLedLatchPin, false);

        return decode_rx_bytes(rx);
#else
        last_tx_ = tx;
        return decode_rx_bytes(mock_rx_);
#endif
    }

    /** @brief Returns the most recently shifted LED bitmask. */
    uint8_t last_led_mask() const noexcept { return last_led_mask_; }

#if !(defined(PICO_ON_DEVICE) && PICO_ON_DEVICE)
    /** @brief Host-only helper to inject raw active-LOW 74HC165N bytes for unit tests. */
    void set_mock_rx_bytes(uint8_t rx0_sr2, uint8_t rx1_sr1) noexcept {
        mock_rx_ = {rx0_sr2, rx1_sr1};
    }

    /** @brief Host-only helper returning the last 2 bytes prepared for SPI TX. */
    std::array<uint8_t, 2> last_tx_bytes() const noexcept { return last_tx_; }
#endif

private:
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
    static spi_inst_t* spi_inst() noexcept {
        if constexpr (Ui::kShiftSpiIndex == 0u) {
            return spi0;
        } else {
            return spi1;
        }
    }
#endif

    uint8_t last_led_mask_ = 0u;
#if !(defined(PICO_ON_DEVICE) && PICO_ON_DEVICE)
    std::array<uint8_t, 2> last_tx_{0x00u, 0x00u};
    std::array<uint8_t, 2> mock_rx_{0xFFu, 0xFFu};
#endif
};

} // namespace arranger::ui
