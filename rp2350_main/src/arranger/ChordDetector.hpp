#pragma once

#include <cstdint>

namespace arranger::arranger {

/**
 * @brief Musical chord qualities recognized by the live arranger engine.
 */
enum class ChordQuality : uint8_t {
    Major = 0,
    Minor,
    Seventh,
    Major7,
    Minor7,
    Sus4,
    Diminished,
    Augmented,
    Power5
};

/**
 * @brief Detected chord state used by NoteTransposer and OLED display.
 */
struct Chord {
    uint8_t root = 0; ///< Pitch class 0=C .. 11=B.
    uint8_t bass = 0; ///< Bass pitch class for slash chords (defaults to root).
    ChordQuality quality = ChordQuality::Major;
    bool valid = false;
};

/**
 * @brief Real-time MIDI chord recognizer with configurable split point and hold mode.
 */
class ChordDetector {
public:
    void set_split_note(uint8_t split_note) noexcept { split_note_ = split_note; }
    void set_hold_enabled(bool enabled) noexcept { hold_enabled_ = enabled; }

    void note_on(uint8_t note) noexcept;
    void note_off(uint8_t note) noexcept;
    void reset() noexcept;

    const Chord& current_chord() const noexcept { return current_chord_; }

private:
    uint8_t split_note_ = 60; ///< Middle C default split.
    bool hold_enabled_ = true;
    uint16_t held_pitch_mask_ = 0;
    Chord current_chord_{};
};

} // namespace arranger::arranger
