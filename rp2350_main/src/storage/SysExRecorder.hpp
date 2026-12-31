#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace arranger::storage {

/**
 * @brief Metadata for a single captured SysEx packet (0xF0 ... 0xF7).
 */
struct SysExFrameMeta {
    uint32_t offset = 0;   ///< Byte offset in shared RAM arena.
    uint32_t length = 0;   ///< Length including leading 0xF0 and trailing 0xF7.
    uint32_t delta_ms = 0; ///< Pause elapsed since previous frame completed.
};

/**
 * @brief Captures multi-packet SysEx dumps into the borrowed RAM playback arena.
 */
class SysExRecorder {
public:
    static constexpr std::size_t kMaxFrames = 512;

    enum class State : uint8_t {
        Idle = 0,
        Armed,
        Receiving,
        Complete,
        Overflow
    };

    void arm(uint8_t* arena_buffer, std::size_t arena_capacity) noexcept;
    void feed_sysex_byte(uint8_t byte, uint32_t now_ms) noexcept;
    void finish() noexcept;

    State state() const noexcept { return state_; }
    std::size_t total_bytes() const noexcept { return bytes_written_; }
    std::size_t frame_count() const noexcept { return frame_count_; }

private:
    uint8_t* buffer_ = nullptr;
    std::size_t capacity_ = 0;
    std::size_t bytes_written_ = 0;
    std::size_t frame_count_ = 0;
    State state_ = State::Idle;
    std::array<SysExFrameMeta, kMaxFrames> frames_{};
};

} // namespace arranger::storage
