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

namespace arranger::display {

/**
 * @brief Lightweight SPI0 TX-only bus adapter for the SSD1309 2.42" 128x64 OLED.
 *
 * Pinout (BoardConfig::Mainboard):
 * - SPI0 @ 8 MHz, Mode 0 (CPOL=0, CPHA=0), MSB first
 * - GP17: CS (software-controlled active LOW)
 * - GP18: SCK (SPI0_SCK)
 * - GP19: MOSI (SPI0_TX)
 * - GP20: DC (LOW = command, HIGH = display RAM data)
 * - GP21: RES (active-LOW hardware reset)
 */
class DisplayBusSpi {
public:
    using Main = config::BoardConfig::Mainboard;

    /**
     * @brief Initializes SPI0 and CS/DC/RES control GPIOs.
     */
    void init() noexcept {
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        spi_init(spi_inst(), Main::kOledSpiBaudHz);
        spi_set_format(spi_inst(), 8u, SPI_CPOL_0, SPI_CPHA_0, SPI_MSB_FIRST);

        gpio_set_function(Main::kOledSckPin, GPIO_FUNC_SPI);
        gpio_set_function(Main::kOledMosiPin, GPIO_FUNC_SPI);

        gpio_init(Main::kOledCsPin);
        gpio_set_dir(Main::kOledCsPin, GPIO_OUT);
        gpio_put(Main::kOledCsPin, true);

        gpio_init(Main::kOledDcPin);
        gpio_set_dir(Main::kOledDcPin, GPIO_OUT);
        gpio_put(Main::kOledDcPin, false);

        gpio_init(Main::kOledResPin);
        gpio_set_dir(Main::kOledResPin, GPIO_OUT);
        gpio_put(Main::kOledResPin, true);
#else
        initialized_ = true;
        clear_trace();
#endif
    }

    /**
     * @brief Performs an active-LOW hardware reset pulse on GP21 (RES).
     */
    void reset() noexcept {
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        gpio_put(Main::kOledCsPin, true);
        gpio_put(Main::kOledResPin, true);
        busy_wait_ms(1u);
        gpio_put(Main::kOledResPin, false);
        busy_wait_ms(10u);
        gpio_put(Main::kOledResPin, true);
        busy_wait_ms(10u);
#else
        ++reset_count_;
#endif
    }

    /**
     * @brief Sends a single SSD1309 command byte (DC = LOW).
     */
    void send_command(uint8_t cmd) noexcept {
        send_commands(&cmd, 1u);
    }

    /**
     * @brief Sends a sequence of SSD1309 command bytes in a single CS transaction (DC = LOW).
     */
    void send_commands(const uint8_t* cmds, std::size_t length) noexcept {
        if (cmds == nullptr || length == 0u) {
            return;
        }
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        gpio_put(Main::kOledDcPin, false);
        gpio_put(Main::kOledCsPin, false);
        spi_write_blocking(spi_inst(), cmds, length);
        gpio_put(Main::kOledCsPin, true);
#else
        for (std::size_t i = 0; i < length; ++i) {
            if (cmd_log_count_ < kCmdLogCapacity) {
                cmd_log_[cmd_log_count_] = cmds[i];
            }
            ++cmd_log_count_;
        }
#endif
    }

    /**
     * @brief Streams display RAM data bytes (DC = HIGH).
     */
    void send_data(const uint8_t* data, std::size_t length) noexcept {
        if (data == nullptr || length == 0u) {
            return;
        }
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        gpio_put(Main::kOledDcPin, true);
        gpio_put(Main::kOledCsPin, false);
        spi_write_blocking(spi_inst(), data, length);
        gpio_put(Main::kOledCsPin, true);
#else
        for (std::size_t i = 0; i < length; ++i) {
            if (data_log_count_ < kDataLogCapacity) {
                data_log_[data_log_count_] = data[i];
            }
            ++data_log_count_;
        }
#endif
    }

#if !(defined(PICO_ON_DEVICE) && PICO_ON_DEVICE)
    static constexpr std::size_t kCmdLogCapacity = 256u;
    static constexpr std::size_t kDataLogCapacity = 1024u;

    void clear_trace() noexcept {
        reset_count_ = 0u;
        cmd_log_count_ = 0u;
        data_log_count_ = 0u;
        cmd_log_.fill(0u);
        data_log_.fill(0u);
    }

    bool is_initialized() const noexcept { return initialized_; }
    uint32_t reset_count() const noexcept { return reset_count_; }
    std::size_t cmd_count() const noexcept { return cmd_log_count_; }
    std::size_t data_count() const noexcept { return data_log_count_; }
    const std::array<uint8_t, kCmdLogCapacity>& cmd_log() const noexcept { return cmd_log_; }
    const std::array<uint8_t, kDataLogCapacity>& data_log() const noexcept { return data_log_; }
#endif

private:
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
    static spi_inst_t* spi_inst() noexcept {
        if constexpr (Main::kOledSpiIndex == 0u) {
            return spi0;
        } else {
            return spi1;
        }
    }
#else
    bool initialized_ = false;
    uint32_t reset_count_ = 0u;
    std::size_t cmd_log_count_ = 0u;
    std::size_t data_log_count_ = 0u;
    std::array<uint8_t, kCmdLogCapacity> cmd_log_{};
    std::array<uint8_t, kDataLogCapacity> data_log_{};
#endif
};

} // namespace arranger::display
