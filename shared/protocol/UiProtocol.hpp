#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace arranger::protocol {

/**
 * @brief Framing constants for the binary RP2350 <-> RP2040 UART link.
 */
struct UiFrameSpec {
    static constexpr uint8_t kSync0 = 0xAA;
    static constexpr uint8_t kSync1 = 0x55;
    static constexpr std::size_t kMaxPayloadBytes = 16;
};

/**
 * @brief Message types exchanged between RP2040 UI and RP2350 Mainboard.
 */
enum class UiMsgType : uint8_t {
    // UI -> Mainboard
    ButtonEvent = 0x01,     ///< Panel button press/release/hold + shift state
    EncoderDelta = 0x02,    ///< Encoder index + signed int8_t delta
    FootswitchEvent = 0x03, ///< Single or paired footswitch bitmask event
    Heartbeat = 0x04,       ///< Periodic liveness ping

    // Mainboard -> UI
    SetLeds = 0x81,         ///< 8-bit LED mask + optional blink mask
    RequestSync = 0x82      ///< Request full switch state snapshot
};

/**
 * @brief Button action types reported by RP2040.
 */
enum class ButtonAction : uint8_t {
    Pressed = 0,
    Released = 1,
    LongHold = 2
};

/**
 * @brief Decoded protocol frame (zero-allocation fixed storage).
 */
struct UiFrame {
    UiMsgType type = UiMsgType::Heartbeat;
    uint8_t length = 0;
    std::array<uint8_t, UiFrameSpec::kMaxPayloadBytes> payload{};
};

/**
 * @brief Computes CRC-8 (polynomial 0x07) over a byte range.
 */
constexpr uint8_t compute_crc8(const uint8_t* data, std::size_t length) noexcept {
    uint8_t crc = 0x00;
    for (std::size_t i = 0; i < length; ++i) {
        crc ^= data[i];
        for (uint8_t bit = 0; bit < 8; ++bit) {
            if ((crc & 0x80u) != 0u) {
                crc = static_cast<uint8_t>((crc << 1u) ^ 0x07u);
            } else {
                crc = static_cast<uint8_t>(crc << 1u);
            }
        }
    }
    return crc;
}

} // namespace arranger::protocol
