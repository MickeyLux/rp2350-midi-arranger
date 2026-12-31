#pragma once

#include <array>
#include <cstdint>

namespace arranger::midi {

/**
 * @brief Per-track humanization settings for timing and velocity variation.
 */
struct HumanizeTrackConfig {
    bool enabled = false;             ///< Enables jitter for this track.
    int32_t max_timing_jitter_us = 0; ///< Max +/- timing offset in microseconds.
    uint8_t max_velocity_jitter = 0;  ///< Max +/- velocity delta (1..127 clamped).
    uint32_t lookahead_us = 20'000;   ///< Base delay allowing early/late Note On shifts.
};

/**
 * @brief Deterministic, zero-allocation humanizer for MIDI Note On/Off pairs.
 */
class Humanizer {
public:
    static constexpr uint8_t kMaxTracks = 16;

    void seed(uint32_t seed_value) noexcept;
    void set_track_config(uint8_t track_index, const HumanizeTrackConfig& config) noexcept;

    void humanize_note_on(
        uint8_t track_index,
        uint8_t base_velocity,
        uint64_t now_us,
        uint64_t& out_fire_at_us,
        uint8_t& out_velocity) noexcept;

private:
    uint32_t next_u32() noexcept;
    int32_t centered_jitter(int32_t max_abs) noexcept;

    uint32_t rng_state_ = 0x9E37'79B9u;
    std::array<HumanizeTrackConfig, kMaxTracks> tracks_{};
};

} // namespace arranger::midi
