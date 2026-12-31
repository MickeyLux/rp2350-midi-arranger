#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace arranger::protocol {

/**
 * @brief Framing constants for the binary RP2350 <-> RP2040 UART link.
 *
 * Wire format:
 *   [0]      0xAA (kSync0)
 *   [1]      0x55 (kSync1)
 *   [2]      type (UiMsgType)
 *   [3]      length (0..16)
 *   [4..4+L) payload bytes
 *   [4+L]    CRC-8 (poly 0x07) over bytes [2..4+L) (type, length, payload)
 */
struct UiFrameSpec {
    static constexpr uint8_t kSync0 = 0xAAu;
    static constexpr uint8_t kSync1 = 0x55u;
    static constexpr std::size_t kHeaderBytes = 4u;
    static constexpr std::size_t kCrcBytes = 1u;
    static constexpr std::size_t kMaxPayloadBytes = 16u;
    static constexpr std::size_t kMaxWireBytes = kHeaderBytes + kMaxPayloadBytes + kCrcBytes;
};

/**
 * @brief Message types exchanged between RP2040 UI and RP2350 Mainboard.
 */
enum class UiMsgType : uint8_t {
    // UI -> Mainboard
    ButtonEvent = 0x01,     ///< [0]=btn_idx, [1]=ButtonAction, [2]=modifiers (bit0=shift)
    EncoderDelta = 0x02,    ///< [0]=enc_idx, [1]=int8_t signed detent delta
    FootswitchEvent = 0x03, ///< [0]=4-bit switch_mask, [1]=flags (bit0=long_hold)
    Heartbeat = 0x04,       ///< [0]=seq, [1]=btn_mask_lo, [2]=btn_mask_hi, [3]=fs_mask

    // Mainboard -> UI
    SetLeds = 0x81,         ///< [0]=steady_led_mask, [1]=blink_led_mask
    RequestSync = 0x82      ///< 0-byte payload: request immediate Heartbeat switch snapshot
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
 * @brief Bitmask flags used in ButtonEvent payload[2].
 */
struct ButtonModifierBits {
    static constexpr uint8_t kShift = 0x01u;
};

/**
 * @brief Bitmask flags used in FootswitchEvent payload[1].
 */
struct FootswitchFlagBits {
    static constexpr uint8_t kLongHold = 0x01u;
};

/**
 * @brief Decoded protocol frame (zero-allocation fixed storage).
 */
struct UiFrame {
    UiMsgType type = UiMsgType::Heartbeat;
    uint8_t length = 0u;
    std::array<uint8_t, UiFrameSpec::kMaxPayloadBytes> payload{};
};

/**
 * @brief Computes CRC-8 (polynomial 0x07) over a byte range.
 */
constexpr uint8_t compute_crc8(const uint8_t* data, std::size_t length) noexcept {
    uint8_t crc = 0x00u;
    for (std::size_t i = 0; i < length; ++i) {
        crc = static_cast<uint8_t>(crc ^ data[i]);
        for (uint8_t bit = 0; bit < 8u; ++bit) {
            if ((crc & 0x80u) != 0u) {
                crc = static_cast<uint8_t>((static_cast<uint32_t>(crc) << 1u) ^ 0x07u);
            } else {
                crc = static_cast<uint8_t>(static_cast<uint32_t>(crc) << 1u);
            }
        }
    }
    return crc;
}

/**
 * @brief Encodes a UiFrame into a wire buffer with sync header and CRC-8.
 * @return Total encoded byte count (5..21), or 0 if frame.length exceeds kMaxPayloadBytes.
 */
constexpr std::size_t encode_frame(
    const UiFrame& frame,
    std::array<uint8_t, UiFrameSpec::kMaxWireBytes>& out_wire) noexcept {
    if (frame.length > UiFrameSpec::kMaxPayloadBytes) {
        return 0u;
    }

    out_wire[0] = UiFrameSpec::kSync0;
    out_wire[1] = UiFrameSpec::kSync1;
    out_wire[2] = static_cast<uint8_t>(frame.type);
    out_wire[3] = frame.length;
    for (std::size_t i = 0; i < frame.length; ++i) {
        out_wire[UiFrameSpec::kHeaderBytes + i] = frame.payload[i];
    }

    const std::size_t crc_span = 2u + static_cast<std::size_t>(frame.length);
    out_wire[UiFrameSpec::kHeaderBytes + frame.length] = compute_crc8(&out_wire[2], crc_span);
    return UiFrameSpec::kHeaderBytes + static_cast<std::size_t>(frame.length) + UiFrameSpec::kCrcBytes;
}

/**
 * @brief Stateful, zero-allocation byte-by-byte parser for UiFrame wire streams.
 */
class UiFrameParser {
public:
    void reset() noexcept {
        state_ = State::WaitSync0;
        payload_pos_ = 0u;
        working_ = UiFrame{};
    }

    /**
     * @brief Feeds one received byte into the parser.
     * @param byte Next UART byte.
     * @param[out] out_frame Populated when this call returns true.
     * @return True if a complete frame passed CRC-8 verification.
     */
    bool feed(uint8_t byte, UiFrame& out_frame) noexcept {
        switch (state_) {
            case State::WaitSync0:
                if (byte == UiFrameSpec::kSync0) {
                    state_ = State::WaitSync1;
                }
                return false;

            case State::WaitSync1:
                if (byte == UiFrameSpec::kSync1) {
                    state_ = State::ReadType;
                } else if (byte != UiFrameSpec::kSync0) {
                    state_ = State::WaitSync0;
                }
                return false;

            case State::ReadType:
                working_ = UiFrame{};
                working_.type = static_cast<UiMsgType>(byte);
                crc_buf_[0] = byte;
                state_ = State::ReadLength;
                return false;

            case State::ReadLength:
                if (byte > UiFrameSpec::kMaxPayloadBytes) {
                    ++framing_errors_;
                    state_ = (byte == UiFrameSpec::kSync0) ? State::WaitSync1 : State::WaitSync0;
                    return false;
                }
                working_.length = byte;
                crc_buf_[1] = byte;
                payload_pos_ = 0u;
                state_ = (byte == 0u) ? State::ReadCrc : State::ReadPayload;
                return false;

            case State::ReadPayload:
                working_.payload[payload_pos_] = byte;
                crc_buf_[2u + payload_pos_] = byte;
                ++payload_pos_;
                if (payload_pos_ >= working_.length) {
                    state_ = State::ReadCrc;
                }
                return false;

            case State::ReadCrc: {
                const uint8_t expected = compute_crc8(
                    crc_buf_.data(),
                    2u + static_cast<std::size_t>(working_.length));
                if (byte == expected) {
                    out_frame = working_;
                    state_ = State::WaitSync0;
                    return true;
                }
                ++crc_errors_;
                state_ = (byte == UiFrameSpec::kSync0) ? State::WaitSync1 : State::WaitSync0;
                return false;
            }
        }
        return false;
    }

    uint32_t crc_errors() const noexcept { return crc_errors_; }
    uint32_t framing_errors() const noexcept { return framing_errors_; }

private:
    enum class State : uint8_t {
        WaitSync0 = 0,
        WaitSync1,
        ReadType,
        ReadLength,
        ReadPayload,
        ReadCrc
    };

    State state_ = State::WaitSync0;
    uint8_t payload_pos_ = 0u;
    UiFrame working_{};
    std::array<uint8_t, 2u + UiFrameSpec::kMaxPayloadBytes> crc_buf_{};
    uint32_t crc_errors_ = 0u;
    uint32_t framing_errors_ = 0u;
};

// -----------------------------------------------------------------------------
// Typed Payload Builders & Decoders
// -----------------------------------------------------------------------------

constexpr UiFrame make_button_event_frame(
    uint8_t button_index,
    ButtonAction action,
    bool shift_held) noexcept {
    UiFrame f{};
    f.type = UiMsgType::ButtonEvent;
    f.length = 3u;
    f.payload[0] = button_index;
    f.payload[1] = static_cast<uint8_t>(action);
    f.payload[2] = shift_held ? ButtonModifierBits::kShift : 0u;
    return f;
}

constexpr bool decode_button_event(
    const UiFrame& frame,
    uint8_t& out_button_index,
    ButtonAction& out_action,
    bool& out_shift_held) noexcept {
    if (frame.type != UiMsgType::ButtonEvent || frame.length < 3u) {
        return false;
    }
    if (frame.payload[1] > static_cast<uint8_t>(ButtonAction::LongHold)) {
        return false;
    }
    out_button_index = frame.payload[0];
    out_action = static_cast<ButtonAction>(frame.payload[1]);
    out_shift_held = (frame.payload[2] & ButtonModifierBits::kShift) != 0u;
    return true;
}

constexpr UiFrame make_encoder_delta_frame(uint8_t encoder_index, int8_t delta) noexcept {
    UiFrame f{};
    f.type = UiMsgType::EncoderDelta;
    f.length = 2u;
    f.payload[0] = encoder_index;
    f.payload[1] = static_cast<uint8_t>(delta);
    return f;
}

constexpr bool decode_encoder_delta(
    const UiFrame& frame,
    uint8_t& out_encoder_index,
    int8_t& out_delta) noexcept {
    if (frame.type != UiMsgType::EncoderDelta || frame.length < 2u) {
        return false;
    }
    out_encoder_index = frame.payload[0];
    out_delta = static_cast<int8_t>(frame.payload[1]);
    return true;
}

constexpr UiFrame make_footswitch_event_frame(uint8_t switch_mask, bool long_hold) noexcept {
    UiFrame f{};
    f.type = UiMsgType::FootswitchEvent;
    f.length = 2u;
    f.payload[0] = static_cast<uint8_t>(switch_mask & 0x0Fu);
    f.payload[1] = long_hold ? FootswitchFlagBits::kLongHold : 0u;
    return f;
}

constexpr bool decode_footswitch_event(
    const UiFrame& frame,
    uint8_t& out_switch_mask,
    bool& out_long_hold) noexcept {
    if (frame.type != UiMsgType::FootswitchEvent || frame.length < 2u) {
        return false;
    }
    out_switch_mask = static_cast<uint8_t>(frame.payload[0] & 0x0Fu);
    out_long_hold = (frame.payload[1] & FootswitchFlagBits::kLongHold) != 0u;
    return true;
}

constexpr UiFrame make_heartbeat_frame(
    uint8_t seq,
    uint16_t button_mask,
    uint8_t footswitch_mask) noexcept {
    UiFrame f{};
    f.type = UiMsgType::Heartbeat;
    f.length = 4u;
    f.payload[0] = seq;
    f.payload[1] = static_cast<uint8_t>(button_mask & 0xFFu);
    f.payload[2] = static_cast<uint8_t>((button_mask >> 8u) & 0xFFu);
    f.payload[3] = static_cast<uint8_t>(footswitch_mask & 0x0Fu);
    return f;
}

constexpr bool decode_heartbeat(
    const UiFrame& frame,
    uint8_t& out_seq,
    uint16_t& out_button_mask,
    uint8_t& out_footswitch_mask) noexcept {
    if (frame.type != UiMsgType::Heartbeat || frame.length < 4u) {
        return false;
    }
    out_seq = frame.payload[0];
    out_button_mask = static_cast<uint16_t>(
        static_cast<uint16_t>(frame.payload[1]) |
        (static_cast<uint16_t>(frame.payload[2]) << 8u));
    out_footswitch_mask = static_cast<uint8_t>(frame.payload[3] & 0x0Fu);
    return true;
}

constexpr UiFrame make_set_leds_frame(uint8_t led_mask, uint8_t blink_mask = 0u) noexcept {
    UiFrame f{};
    f.type = UiMsgType::SetLeds;
    f.length = 2u;
    f.payload[0] = led_mask;
    f.payload[1] = blink_mask;
    return f;
}

constexpr bool decode_set_leds(
    const UiFrame& frame,
    uint8_t& out_led_mask,
    uint8_t& out_blink_mask) noexcept {
    if (frame.type != UiMsgType::SetLeds || frame.length < 1u) {
        return false;
    }
    out_led_mask = frame.payload[0];
    out_blink_mask = (frame.length >= 2u) ? frame.payload[1] : 0u;
    return true;
}

constexpr UiFrame make_request_sync_frame() noexcept {
    UiFrame f{};
    f.type = UiMsgType::RequestSync;
    f.length = 0u;
    return f;
}

} // namespace arranger::protocol
