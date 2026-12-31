#pragma once

#include <cstdint>

namespace arranger::midi {

/**
 * @brief Fixed-point tempo and tick accumulator for drift-free timing.
 *
 * Advances a high-resolution internal PPQN grid (for example 480 PPQN) using
 * an error accumulator so fractional microsecond steps do not accumulate drift,
 * and derives exact 24-PPQN MIDI Clock pulses without humanization jitter.
 */
class TempoAccumulator {
public:
    /**
     * @brief Configures the master PPQN resolution and initial tempo.
     * @param ppqn Internal ticks per quarter note (must be divisible by 24).
     * @param bpm Initial tempo in beats per minute.
     */
    void configure(uint32_t ppqn, double bpm) noexcept {
        ppqn_ = (ppqn >= kMidiClockPpqn && (ppqn % kMidiClockPpqn) == 0u) ? ppqn : 480u;
        clock_divisor_ = ppqn_ / kMidiClockPpqn;
        set_bpm(bpm);
        reset();
    }

    /**
     * @brief Updates the tempo without resetting accumulated phase.
     * @param bpm New tempo in beats per minute.
     */
    void set_bpm(double bpm) noexcept {
        if (bpm < 20.0) {
            bpm = 20.0;
        } else if (bpm > 300.0) {
            bpm = 300.0;
        }
        const double us_per_tick = 60'000'000.0 / (bpm * static_cast<double>(ppqn_));
        step_fixed_us_ = static_cast<uint64_t>(us_per_tick * static_cast<double>(kFixedScale) + 0.5);
    }

    /**
     * @brief Resets tick and clock-divider counters for playback start.
     */
    void reset() noexcept {
        accum_fixed_us_ = 0;
        tick_count_ = 0;
        clock_phase_ = 0;
    }

    /**
     * @brief Advances by one internal tick and returns its duration in microseconds.
     * @param[out] emit_midi_clock Set to true when a 24-PPQN 0xF8 pulse is due.
     * @return Duration of the current tick in microseconds.
     */
    uint32_t advance_tick(bool& emit_midi_clock) noexcept {
        emit_midi_clock = (clock_phase_ == 0u);
        ++clock_phase_;
        if (clock_phase_ >= clock_divisor_) {
            clock_phase_ = 0u;
        }
        ++tick_count_;

        accum_fixed_us_ += step_fixed_us_;
        const uint32_t whole_us = static_cast<uint32_t>(accum_fixed_us_ >> 32u);
        accum_fixed_us_ &= (kFixedScale - 1ULL);
        return whole_us;
    }

    /** @brief Returns the configured internal PPQN resolution. */
    uint32_t ppqn() const noexcept { return ppqn_; }

    /** @brief Returns the total internal ticks elapsed since reset(). */
    uint64_t tick_count() const noexcept { return tick_count_; }

private:
    static constexpr uint64_t kFixedScale = 1ULL << 32u;
    static constexpr uint32_t kMidiClockPpqn = 24u;

    uint32_t ppqn_ = 480u;
    uint32_t clock_divisor_ = 20u;
    uint64_t step_fixed_us_ = 0u;
    uint64_t accum_fixed_us_ = 0u;
    uint64_t tick_count_ = 0u;
    uint32_t clock_phase_ = 0u;
};

} // namespace arranger::midi
