#pragma once

#include <cstdint>
#include "ChordDetector.hpp"
#include "storage/SongFormat.hpp"

namespace arranger::arranger {

/**
 * @brief State machine for open-ended Guitar Solo Mode inside Song Mode.
 */
enum class SoloModeState : uint8_t {
    Idle = 0,        ///< Normal linear song progression.
    SoloArmed,       ///< Footswitch pressed; enters solo loop at next bar/region.
    SoloLooping,     ///< Loops current solo chord progression indefinitely.
    SoloExiting      ///< Exit requested; finishes current bar/fill, resumes song.
};

/**
 * @brief Drives ArrangerController with pre-programmed chords, sections, and Guitar Solo Mode.
 */
class SongSequencer {
public:
    void load_song(const storage::SongSheet* song) noexcept;
    void reset() noexcept;

    /** @brief Toggles Guitar Solo Mode (typically triggered via footswitch). */
    void toggle_guitar_solo() noexcept;

    /** @brief Advances song state on each bar/beat boundary. */
    void on_beat(uint16_t bar_index, uint8_t beat_index) noexcept;

    SoloModeState solo_state() const noexcept { return solo_state_; }
    const Chord& active_chord() const noexcept { return active_chord_; }

private:
    const storage::SongSheet* song_ = nullptr;
    SoloModeState solo_state_ = SoloModeState::Idle;
    uint16_t step_cursor_ = 0;
    Chord active_chord_{};
};

} // namespace arranger::arranger
