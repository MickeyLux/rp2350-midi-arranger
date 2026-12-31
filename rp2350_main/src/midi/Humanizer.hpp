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
    static constexpr uint8_t kMaxTracks = 16u;

    void seed(uint32_t seed_value) noexcept {
        rng_state_ = (seed_value != 0u) ? seed_value : 0x9E37'79B9u;
    }

    void set_track_config(uint8_t track_index, const HumanizeTrackConfig& config) noexcept {
        if (track_index < kMaxTracks) {
            tracks_[track_index] = config;
        }
    }

    const HumanizeTrackConfig& track_config(uint8_t track_index) const noexcept {
        return tracks_[(track_index < kMaxTracks) ? track_index : 0u];
    }

    void humanize_note_on(
        uint8_t track_index,
        uint8_t base_velocity,
        uint64_t now_us,
        uint64_t& out_fire_at_us,
        uint8_t& out_velocity) noexcept {
        if (track_index >= kMaxTracks || !tracks_[track_index].enabled) {
            out_fire_at_us = now_us;
            out_velocity = clamp_velocity(static_cast<int32_t>(base_velocity));
            return;
        }

        const HumanizeTrackConfig& cfg = tracks_[track_index];
        const int32_t max_t = (cfg.max_timing_jitter_us > 0) ? cfg.max_timing_jitter_us : 0;
        const int32_t timing_delta = centered_jitter(max_t);
        const int64_t offset_us = static_cast<int64_t>(cfg.lookahead_us) + static_cast<int64_t>(timing_delta);
        out_fire_at_us = (offset_us > 0) ? (now_us + static_cast<uint64_t>(offset_us)) : now_us;

        const int32_t vel_delta = centered_jitter(static_cast<int32_t>(cfg.max_velocity_jitter));
        out_velocity = clamp_velocity(static_cast<int32_t>(base_velocity) + vel_delta);
    }

private:
    static constexpr uint8_t clamp_velocity(int32_t v) noexcept {
        if (v < 1) {
            return 1u;
        }
        if (v > 127) {
            return 127u;
        }
        return static_cast<uint8_t>(v);
    }

    uint32_t next_u32() noexcept {
        uint32_t x = rng_state_;
        x ^= x << 13u;
        x ^= x >> 17u;
        x ^= x << 5u;
        rng_state_ = x;
        return x;
    }

    int32_t centered_jitter(int32_t max_abs) noexcept {
        if (max_abs <= 0) {
            return 0;
        }
        const uint32_t span = static_cast<uint32_t>(max_abs) * 2u + 1u;
        const uint32_t sample = next_u32() % span;
        return static_cast<int32_t>(sample) - max_abs;
    }

    uint32_t rng_state_ = 0x9E37'79B9u;
    std::array<HumanizeTrackConfig, kMaxTracks> tracks_{};
};

} // namespace arranger::midi
