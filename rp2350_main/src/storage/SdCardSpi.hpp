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

namespace arranger::storage {

/**
 * @brief Detected SD card protocol and addressing class.
 */
enum class SdCardType : uint8_t {
    None = 0,
    SdV1,      ///< SDSC v1.x (byte-addressed: addr = lba * 512)
    SdV2Byte,  ///< SDSC v2.0 (byte-addressed: addr = lba * 512)
    SdV2Block  ///< SDHC / SDXC (block-addressed: addr = lba)
};

/**
 * @brief Status codes returned by SdCardSpi block operations.
 */
enum class SdResult : uint8_t {
    Ok = 0,
    NoCard,
    NotInitialized,
    Timeout,
    CommandError,
    DataError,
    WriteRejected,
    InvalidArg
};

/**
 * @brief SPI1 Micro-SD block driver for RP2350 (SD v1 / SDSC v2 / SDHC / SDXC).
 *
 * Pinout & electrical setup (BoardConfig::Mainboard):
 * - SPI1 Mode 0 (CPOL=0, CPHA=0), MSB first
 * - 400 kHz during card identification, ramped to 12 MHz once initialized
 * - GP12: MISO (10 kOhm external pull-up to +3V3_PERIPH)
 * - GP13: CS   (software-controlled active LOW, 10 kOhm external pull-up)
 * - GP14: SCK
 * - GP15: MOSI
 * - GP26: CD   (Card Detect, active LOW)
 *
 * Zero dynamic allocation; ready to back FatFs diskio or raw 512-byte sector access.
 */
class SdCardSpi {
public:
    using Main = config::BoardConfig::Mainboard;

    static constexpr uint32_t kSectorSize = 512u;

    // Standard SD SPI commands
    static constexpr uint8_t kCmd0GoIdleState = 0u;
    static constexpr uint8_t kCmd8SendIfCond = 8u;
    static constexpr uint8_t kCmd16SetBlocklen = 16u;
    static constexpr uint8_t kCmd17ReadSingleBlock = 17u;
    static constexpr uint8_t kCmd24WriteBlock = 24u;
    static constexpr uint8_t kCmd55AppCmd = 55u;
    static constexpr uint8_t kCmd58ReadOcr = 58u;
    static constexpr uint8_t kAcmd41SdSendOpCond = 41u;

    // SD SPI tokens
    static constexpr uint8_t kTokenStartBlock = 0xFEu;
    static constexpr uint8_t kDataRespMask = 0x1Fu;
    static constexpr uint8_t kDataRespAccepted = 0x05u;

    /**
     * @brief Computes 7-bit SD command CRC-7 (polynomial x^7 + x^3 + 1 = 0x09).
     */
    static constexpr uint8_t compute_crc7(const uint8_t* data, std::size_t length) noexcept {
        uint8_t crc = 0x00u;
        for (std::size_t i = 0; i < length; ++i) {
            uint8_t b = data[i];
            for (uint8_t bit = 0; bit < 8u; ++bit) {
                crc = static_cast<uint8_t>(static_cast<uint32_t>(crc) << 1u);
                if (((b ^ crc) & 0x80u) != 0u) {
                    crc = static_cast<uint8_t>(crc ^ 0x09u);
                }
                b = static_cast<uint8_t>(static_cast<uint32_t>(b) << 1u);
            }
        }
        return static_cast<uint8_t>(crc & 0x7Fu);
    }

    /**
     * @brief Builds a complete 6-byte SD SPI command frame with CRC-7 and stop bit.
     */
    static constexpr std::array<uint8_t, 6> make_command_packet(uint8_t cmd, uint32_t arg) noexcept {
        std::array<uint8_t, 6> pkt{
            static_cast<uint8_t>(0x40u | (cmd & 0x3Fu)),
            static_cast<uint8_t>((arg >> 24u) & 0xFFu),
            static_cast<uint8_t>((arg >> 16u) & 0xFFu),
            static_cast<uint8_t>((arg >> 8u) & 0xFFu),
            static_cast<uint8_t>(arg & 0xFFu),
            0x01u
        };
        const uint8_t crc7 = compute_crc7(pkt.data(), 5u);
        pkt[5] = static_cast<uint8_t>((static_cast<uint32_t>(crc7) << 1u) | 0x01u);
        return pkt;
    }

    /**
     * @brief Initializes SPI1 peripheral and CS/CD GPIOs (does not mount the card yet).
     */
    void init_bus() noexcept {
        initialized_ = false;
        card_type_ = SdCardType::None;
        current_baud_hz_ = Main::kSdInitBaudHz;
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        spi_init(spi_inst(), Main::kSdInitBaudHz);
        spi_set_format(spi_inst(), 8u, SPI_CPOL_0, SPI_CPHA_0, SPI_MSB_FIRST);

        gpio_set_function(Main::kSdMisoPin, GPIO_FUNC_SPI);
        gpio_set_function(Main::kSdSckPin, GPIO_FUNC_SPI);
        gpio_set_function(Main::kSdMosiPin, GPIO_FUNC_SPI);

        gpio_init(Main::kSdCsPin);
        gpio_set_dir(Main::kSdCsPin, GPIO_OUT);
        gpio_put(Main::kSdCsPin, true);

        gpio_init(Main::kSdCdPin);
        gpio_set_dir(Main::kSdCdPin, GPIO_IN);
        gpio_pull_up(Main::kSdCdPin);
#else
        bus_initialized_ = true;
        cs_low_ = false;
#endif
    }

    /**
     * @brief Returns true if a Micro-SD card is mechanically detected (GP26 active LOW).
     */
    bool is_card_present() const noexcept {
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        return !gpio_get(Main::kSdCdPin);
#else
        return mock_card_present_;
#endif
    }

    /**
     * @brief Runs the SD SPI power-up and identification handshake (400 kHz -> 12 MHz).
     */
    SdResult initialize_card() noexcept {
        initialized_ = false;
        card_type_ = SdCardType::None;

        if (!is_card_present()) {
            return SdResult::NoCard;
        }

        set_baudrate(Main::kSdInitBaudHz);
        deselect_card();

        // Send >= 80 dummy clock cycles (10 bytes of 0xFF) with CS HIGH to enter SPI mode.
        for (std::size_t i = 0; i < 10u; ++i) {
            (void)spi_transfer_byte(0xFFu);
        }

        // 1. CMD0 (GO_IDLE_STATE) -> expect R1 == 0x01 (In Idle State)
        uint8_t r1 = 0xFFu;
        for (std::size_t attempt = 0; attempt < 8u; ++attempt) {
            select_card();
            r1 = send_command_r1(kCmd0GoIdleState, 0u);
            deselect_card();
            if (r1 == 0x01u) {
                break;
            }
        }
        if (r1 != 0x01u) {
            return SdResult::CommandError;
        }

        // 2. CMD8 (SEND_IF_COND, 2.7-3.6V, check pattern 0xAA)
        select_card();
        r1 = send_command_r1(kCmd8SendIfCond, 0x0000'01AAu);
        if (r1 == 0x01u) {
            std::array<uint8_t, 4> r7{};
            for (uint8_t& b : r7) {
                b = spi_transfer_byte(0xFFu);
            }
            deselect_card();

            if (((r7[2] & 0x0Fu) != 0x01u) || (r7[3] != 0xAAu)) {
                return SdResult::CommandError;
            }

            // SD v2.0+: poll CMD55 + ACMD41 (HCS=1) until card leaves idle state (R1 == 0x00)
            const SdResult acmd_res = wait_acmd41_ready(0x4000'0000u);
            if (acmd_res != SdResult::Ok) {
                return acmd_res;
            }

            // CMD58 (READ_OCR) to determine CCS bit (SDHC/SDXC block addressing vs SDSC byte addressing)
            select_card();
            r1 = send_command_r1(kCmd58ReadOcr, 0u);
            std::array<uint8_t, 4> ocr{};
            if (r1 == 0x00u) {
                for (uint8_t& b : ocr) {
                    b = spi_transfer_byte(0xFFu);
                }
            }
            deselect_card();
            if (r1 != 0x00u) {
                return SdResult::CommandError;
            }

            if ((ocr[0] & 0x40u) != 0u) {
                card_type_ = SdCardType::SdV2Block;
            } else {
                card_type_ = SdCardType::SdV2Byte;
                if (set_block_length_512() != SdResult::Ok) {
                    card_type_ = SdCardType::None;
                    return SdResult::CommandError;
                }
            }
        } else if ((r1 & 0x04u) != 0u) {
            // Illegal command -> SD v1.x card
            deselect_card();
            const SdResult acmd_res = wait_acmd41_ready(0x0000'0000u);
            if (acmd_res != SdResult::Ok) {
                return acmd_res;
            }
            card_type_ = SdCardType::SdV1;
            if (set_block_length_512() != SdResult::Ok) {
                card_type_ = SdCardType::None;
                return SdResult::CommandError;
            }
        } else {
            deselect_card();
            return SdResult::CommandError;
        }

        // Ramp SPI1 clock to 12 MHz now that card initialization is complete.
        set_baudrate(Main::kSdRunBaudHz);
        initialized_ = true;
        return SdResult::Ok;
    }

    /**
     * @brief Releases the logical card state and drops SPI1 back to safe idle clock.
     */
    void deinitialize_card() noexcept {
        deselect_card();
        initialized_ = false;
        card_type_ = SdCardType::None;
        set_baudrate(Main::kSdInitBaudHz);
    }

    /**
     * @brief Reads one 512-byte sector via CMD17 (READ_SINGLE_BLOCK).
     */
    SdResult read_sector(uint32_t lba, uint8_t* out_sector) noexcept {
        if (out_sector == nullptr) {
            return SdResult::InvalidArg;
        }
        if (!is_card_present()) {
            initialized_ = false;
            return SdResult::NoCard;
        }
        if (!initialized_) {
            return SdResult::NotInitialized;
        }

        const uint32_t addr = sector_to_address(lba);
        select_card();
        if (!wait_card_ready()) {
            deselect_card();
            return SdResult::Timeout;
        }

        const uint8_t r1 = send_command_r1(kCmd17ReadSingleBlock, addr);
        if (r1 != 0x00u) {
            deselect_card();
            return SdResult::CommandError;
        }

        uint8_t token = 0xFFu;
        for (uint32_t i = 0; i < kDataTokenPollBytes; ++i) {
            token = spi_transfer_byte(0xFFu);
            if (token != 0xFFu) {
                break;
            }
        }
        if (token != kTokenStartBlock) {
            deselect_card();
            return (token == 0xFFu) ? SdResult::Timeout : SdResult::DataError;
        }

        spi_read_block(out_sector, kSectorSize);
        // Discard trailing 16-bit CRC
        (void)spi_transfer_byte(0xFFu);
        (void)spi_transfer_byte(0xFFu);

        deselect_card();
        return SdResult::Ok;
    }

    /**
     * @brief Writes one 512-byte sector via CMD24 (WRITE_BLOCK).
     */
    SdResult write_sector(uint32_t lba, const uint8_t* sector) noexcept {
        if (sector == nullptr) {
            return SdResult::InvalidArg;
        }
        if (!is_card_present()) {
            initialized_ = false;
            return SdResult::NoCard;
        }
        if (!initialized_) {
            return SdResult::NotInitialized;
        }

        const uint32_t addr = sector_to_address(lba);
        select_card();
        if (!wait_card_ready()) {
            deselect_card();
            return SdResult::Timeout;
        }

        const uint8_t r1 = send_command_r1(kCmd24WriteBlock, addr);
        if (r1 != 0x00u) {
            deselect_card();
            return SdResult::CommandError;
        }

        // Send 1 dummy byte, start-block token (0xFE), 512 data bytes, and 2 dummy CRC bytes.
        (void)spi_transfer_byte(0xFFu);
        (void)spi_transfer_byte(kTokenStartBlock);
        spi_write_block(sector, kSectorSize);
        (void)spi_transfer_byte(0xFFu);
        (void)spi_transfer_byte(0xFFu);

        const uint8_t data_resp = spi_transfer_byte(0xFFu);
        if ((data_resp & kDataRespMask) != kDataRespAccepted) {
            deselect_card();
            return SdResult::WriteRejected;
        }

        if (!wait_card_ready()) {
            deselect_card();
            return SdResult::Timeout;
        }

        deselect_card();
        return SdResult::Ok;
    }

    /**
     * @brief Reads @p count contiguous 512-byte sectors starting at @p start_lba.
     */
    SdResult read_sectors(uint32_t start_lba, uint8_t* out_buf, uint32_t count) noexcept {
        if (out_buf == nullptr && count > 0u) {
            return SdResult::InvalidArg;
        }
        for (uint32_t i = 0; i < count; ++i) {
            const SdResult res = read_sector(start_lba + i, out_buf + (i * kSectorSize));
            if (res != SdResult::Ok) {
                return res;
            }
        }
        return SdResult::Ok;
    }

    /**
     * @brief Writes @p count contiguous 512-byte sectors starting at @p start_lba.
     */
    SdResult write_sectors(uint32_t start_lba, const uint8_t* buf, uint32_t count) noexcept {
        if (buf == nullptr && count > 0u) {
            return SdResult::InvalidArg;
        }
        for (uint32_t i = 0; i < count; ++i) {
            const SdResult res = write_sector(start_lba + i, buf + (i * kSectorSize));
            if (res != SdResult::Ok) {
                return res;
            }
        }
        return SdResult::Ok;
    }

    /**
     * @brief Ensures the card has finished any pending internal flash write cycle (FatFs CTRL_SYNC).
     */
    SdResult sync() noexcept {
        if (!is_card_present()) {
            initialized_ = false;
            return SdResult::NoCard;
        }
        if (!initialized_) {
            return SdResult::NotInitialized;
        }
        select_card();
        const bool ready = wait_card_ready();
        deselect_card();
        return ready ? SdResult::Ok : SdResult::Timeout;
    }

    bool is_initialized() const noexcept { return initialized_; }
    SdCardType card_type() const noexcept { return card_type_; }
    uint32_t current_baud_hz() const noexcept { return current_baud_hz_; }

#if !(defined(PICO_ON_DEVICE) && PICO_ON_DEVICE)
    using MockSpiTransferFn = uint8_t (*)(uint8_t tx, bool cs_low, void* ctx);

    void set_mock_transport(MockSpiTransferFn fn, void* ctx) noexcept {
        mock_xfer_ = fn;
        mock_ctx_ = ctx;
    }

    void set_mock_card_present(bool present) noexcept { mock_card_present_ = present; }
    bool is_bus_initialized() const noexcept { return bus_initialized_; }
#endif

private:
    static constexpr uint32_t kReadyPollBytes = 65'536u;
    static constexpr uint32_t kDataTokenPollBytes = 32'768u;
    static constexpr uint32_t kAcmd41MaxRetries = 2'000u;

    uint32_t sector_to_address(uint32_t lba) const noexcept {
        return (card_type_ == SdCardType::SdV2Block) ? lba : (lba * kSectorSize);
    }

    SdResult wait_acmd41_ready(uint32_t arg) noexcept {
        for (uint32_t attempt = 0; attempt < kAcmd41MaxRetries; ++attempt) {
            select_card();
            const uint8_t r1_55 = send_command_r1(kCmd55AppCmd, 0u);
            deselect_card();
            if (r1_55 > 0x01u) {
                return SdResult::CommandError;
            }

            select_card();
            const uint8_t r1_41 = send_command_r1(kAcmd41SdSendOpCond, arg);
            deselect_card();
            if (r1_41 == 0x00u) {
                return SdResult::Ok;
            }
            if (r1_41 != 0x01u) {
                return SdResult::CommandError;
            }
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
            busy_wait_us_32(500u);
#endif
        }
        return SdResult::Timeout;
    }

    SdResult set_block_length_512() noexcept {
        select_card();
        const uint8_t r1 = send_command_r1(kCmd16SetBlocklen, kSectorSize);
        deselect_card();
        return (r1 == 0x00u) ? SdResult::Ok : SdResult::CommandError;
    }

    uint8_t send_command_r1(uint8_t cmd, uint32_t arg) noexcept {
        const auto pkt = make_command_packet(cmd, arg);
        for (uint8_t b : pkt) {
            (void)spi_transfer_byte(b);
        }
        // NCR: up to 8 dummy bytes until MSB clears (bit 7 == 0)
        for (uint8_t i = 0; i < 10u; ++i) {
            const uint8_t resp = spi_transfer_byte(0xFFu);
            if ((resp & 0x80u) == 0u) {
                return resp;
            }
        }
        return 0xFFu;
    }

    bool wait_card_ready() noexcept {
        for (uint32_t i = 0; i < kReadyPollBytes; ++i) {
            if (spi_transfer_byte(0xFFu) == 0xFFu) {
                return true;
            }
        }
        return false;
    }

    void select_card() noexcept {
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        gpio_put(Main::kSdCsPin, false);
#else
        cs_low_ = true;
#endif
        // Leading clock byte after CS assertion
        (void)spi_transfer_byte(0xFFu);
    }

    void deselect_card() noexcept {
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        gpio_put(Main::kSdCsPin, true);
#else
        cs_low_ = false;
#endif
        // Mandatory trailing 8 clocks with CS HIGH so the SD card releases MISO
        (void)spi_transfer_byte(0xFFu);
    }

    void set_baudrate(uint32_t baud_hz) noexcept {
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        current_baud_hz_ = spi_set_baudrate(spi_inst(), baud_hz);
#else
        current_baud_hz_ = baud_hz;
#endif
    }

    uint8_t spi_transfer_byte(uint8_t tx) noexcept {
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        uint8_t rx = 0xFFu;
        spi_write_read_blocking(spi_inst(), &tx, &rx, 1u);
        return rx;
#else
        if (mock_xfer_ != nullptr) {
            return mock_xfer_(tx, cs_low_, mock_ctx_);
        }
        return 0xFFu;
#endif
    }

    void spi_read_block(uint8_t* dst, std::size_t length) noexcept {
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        spi_read_blocking(spi_inst(), 0xFFu, dst, length);
#else
        for (std::size_t i = 0; i < length; ++i) {
            dst[i] = spi_transfer_byte(0xFFu);
        }
#endif
    }

    void spi_write_block(const uint8_t* src, std::size_t length) noexcept {
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        spi_write_blocking(spi_inst(), src, length);
#else
        for (std::size_t i = 0; i < length; ++i) {
            (void)spi_transfer_byte(src[i]);
        }
#endif
    }

#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
    static spi_inst_t* spi_inst() noexcept {
        if constexpr (Main::kSdSpiIndex == 0u) {
            return spi0;
        } else {
            return spi1;
        }
    }
#else
    bool bus_initialized_ = false;
    bool cs_low_ = false;
    bool mock_card_present_ = false;
    MockSpiTransferFn mock_xfer_ = nullptr;
    void* mock_ctx_ = nullptr;
#endif

    bool initialized_ = false;
    SdCardType card_type_ = SdCardType::None;
    uint32_t current_baud_hz_ = Main::kSdInitBaudHz;
};

} // namespace arranger::storage
