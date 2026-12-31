#pragma once

#include <array>
#include <cstddef>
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
 * @brief Chord recognition mode for the left-hand split zone.
 */
enum class ChordRecognitionMode : uint8_t {
    Fingered = 0, ///< Multi-finger recognition (all inversions, 2+ notes; ignores stray 1-key touches).
    Easy          ///< Single-finger + multi-finger (1 key = Major triad; 2+ keys = full Fingered).
};

/**
 * @brief Detected chord state used by NoteTransposer and OLED display.
 */
struct Chord {
    uint8_t root = 0u; ///< Pitch class 0=C .. 11=B.
    uint8_t bass = 0u; ///< Bass pitch class for slash chords (defaults to root).
    ChordQuality quality = ChordQuality::Major;
    bool valid = false;

    constexpr bool operator==(const Chord& other) const noexcept {
        return valid == other.valid &&
               root == other.root &&
               bass == other.bass &&
               quality == other.quality;
    }

    constexpr bool operator!=(const Chord& other) const noexcept {
        return !(*this == other);
    }
};

/**
 * @brief Real-time MIDI chord recognizer with configurable split point, sustain, and hold mode.
 *
 * Zero-allocation bitmask analyzer tracking exact 128-key active and sustained states so
 * octave doublings, inversions, slash-chord bass notes, and sustain pedal (CC 64) work
 * deterministically in real time.
 */
class ChordDetector {
public:
    void set_split_note(uint8_t split_note) noexcept {
        split_note_ = (split_note <= 127u) ? split_note : 127u;
    }

    void set_hold_enabled(bool enabled) noexcept {
        hold_enabled_ = enabled;
        if (!hold_enabled_ && !has_held_notes()) {
            current_chord_.valid = false;
        }
    }

    void set_mode(ChordRecognitionMode mode) noexcept {
        mode_ = mode;
        evaluate();
    }

    uint8_t split_note() const noexcept { return split_note_; }
    bool hold_enabled() const noexcept { return hold_enabled_; }
    ChordRecognitionMode mode() const noexcept { return mode_; }

    /**
     * @brief Processes a Note On in the chord zone (ignores notes > split_note_).
     */
    void note_on(uint8_t note) noexcept {
        if (note > split_note_ || note > 127u) {
            return;
        }
        set_bit(active_notes_, note);
        clear_bit(sustained_notes_, note);
        evaluate();
    }

    /**
     * @brief Processes a Note Off (moves key to sustained set while CC 64 pedal is held).
     */
    void note_off(uint8_t note) noexcept {
        if (note > 127u) {
            return;
        }
        if (!test_bit(active_notes_, note)) {
            return;
        }
        clear_bit(active_notes_, note);
        if (sustain_down_) {
            set_bit(sustained_notes_, note);
        }
        evaluate();
    }

    /**
     * @brief Updates MIDI sustain pedal state (CC 64 >= 64).
     */
    void set_sustain(bool down) noexcept {
        if (sustain_down_ == down) {
            return;
        }
        sustain_down_ = down;
        if (!sustain_down_) {
            sustained_notes_ = {0u, 0u};
            evaluate();
        }
    }

    /**
     * @brief Clears all active/sustained keys and invalidates the current chord.
     */
    void reset() noexcept {
        active_notes_ = {0u, 0u};
        sustained_notes_ = {0u, 0u};
        sustain_down_ = false;
        held_pitch_mask_ = 0u;
        current_chord_ = Chord{};
    }

    const Chord& current_chord() const noexcept { return current_chord_; }
    uint16_t held_pitch_mask() const noexcept { return held_pitch_mask_; }

    bool has_held_notes() const noexcept {
        return ((active_notes_[0] | sustained_notes_[0]) != 0u) ||
               ((active_notes_[1] | sustained_notes_[1]) != 0u);
    }

    /**
     * @brief Formats a Chord into a short OLED-friendly ASCII string (e.g. "Cmaj7", "G/B", "---").
     */
    static void format_chord_name(const Chord& chord, char (&out)[12]) noexcept {
        static constexpr const char* kNoteNames[12] = {
            "C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"
        };
        if (!chord.valid) {
            out[0] = '-';
            out[1] = '-';
            out[2] = '-';
            out[3] = '\0';
            return;
        }

        std::size_t pos = 0u;
        auto append = [&](const char* s) noexcept {
            while (*s != '\0' && pos < 11u) {
                out[pos++] = *s++;
            }
        };

        append(kNoteNames[chord.root % 12u]);
        switch (chord.quality) {
            case ChordQuality::Major: break;
            case ChordQuality::Minor: append("m"); break;
            case ChordQuality::Seventh: append("7"); break;
            case ChordQuality::Major7: append("maj7"); break;
            case ChordQuality::Minor7: append("m7"); break;
            case ChordQuality::Sus4: append("sus4"); break;
            case ChordQuality::Diminished: append("dim"); break;
            case ChordQuality::Augmented: append("aug"); break;
            case ChordQuality::Power5: append("5"); break;
        }
        if ((chord.bass % 12u) != (chord.root % 12u)) {
            append("/");
            append(kNoteNames[chord.bass % 12u]);
        }
        out[pos] = '\0';
    }

private:
    struct ChordTemplate {
        uint16_t mask;
        ChordQuality quality;
    };

    // Ordered from most specific (4-note) to triads, shell sevenths, and 2-note dyads.
    static constexpr std::array<ChordTemplate, 14> kTemplates = {{
        // 4-note chords
        {0x0891u, ChordQuality::Major7},     // 1, M3, P5, M7
        {0x0491u, ChordQuality::Seventh},    // 1, M3, P5, m7
        {0x0489u, ChordQuality::Minor7},     // 1, m3, P5, m7
        // 3-note triads
        {0x0091u, ChordQuality::Major},      // 1, M3, P5
        {0x0089u, ChordQuality::Minor},      // 1, m3, P5
        {0x00A1u, ChordQuality::Sus4},       // 1, P4, P5
        {0x0049u, ChordQuality::Diminished}, // 1, m3, b5
        {0x0111u, ChordQuality::Augmented},  // 1, M3, #5
        // 3-note shell sevenths (omitted 5th)
        {0x0811u, ChordQuality::Major7},     // 1, M3, M7
        {0x0411u, ChordQuality::Seventh},    // 1, M3, m7
        {0x0409u, ChordQuality::Minor7},     // 1, m3, m7
        // 2-note dyads
        {0x0081u, ChordQuality::Power5},     // 1, P5
        {0x0011u, ChordQuality::Major},      // 1, M3
        {0x0009u, ChordQuality::Minor}       // 1, m3
    }};

    static void set_bit(std::array<uint64_t, 2>& bits, uint8_t note) noexcept {
        bits[note >> 6u] |= (1ULL << (note & 63u));
    }

    static void clear_bit(std::array<uint64_t, 2>& bits, uint8_t note) noexcept {
        bits[note >> 6u] &= ~(1ULL << (note & 63u));
    }

    static bool test_bit(const std::array<uint64_t, 2>& bits, uint8_t note) noexcept {
        return ((bits[note >> 6u] >> (note & 63u)) & 1ULL) != 0ULL;
    }

    static constexpr uint16_t rotate_right_12(uint16_t mask, uint8_t shift) noexcept {
        const uint8_t s = static_cast<uint8_t>(shift % 12u);
        const uint32_t m = static_cast<uint32_t>(mask);
        const uint16_t lo = static_cast<uint16_t>(m >> s);
        const uint16_t hi = static_cast<uint16_t>((m << (12u - s)) & 0x0FFFu);
        return static_cast<uint16_t>((lo | hi) & 0x0FFFu);
    }

    static constexpr uint8_t popcount12(uint16_t mask) noexcept {
        uint8_t c = 0u;
        for (uint8_t i = 0u; i < 12u; ++i) {
            if ((mask & static_cast<uint16_t>(1u << i)) != 0u) {
                ++c;
            }
        }
        return c;
    }

    void evaluate() noexcept {
        const std::array<uint64_t, 2> combined = {
            active_notes_[0] | sustained_notes_[0],
            active_notes_[1] | sustained_notes_[1]
        };

        uint16_t pc_mask = 0u;
        uint8_t lowest_note = 128u;
        for (uint8_t note = 0u; note <= 127u; ++note) {
            if (test_bit(combined, note)) {
                if (lowest_note == 128u) {
                    lowest_note = note;
                }
                pc_mask = static_cast<uint16_t>(pc_mask | static_cast<uint16_t>(1u << (note % 12u)));
            }
        }
        held_pitch_mask_ = pc_mask;

        if (lowest_note == 128u) {
            if (!hold_enabled_) {
                current_chord_.valid = false;
            }
            return;
        }

        const uint8_t bass_pc = static_cast<uint8_t>(lowest_note % 12u);
        const uint8_t pc_count = popcount12(pc_mask);

        if (pc_count == 1u) {
            if (mode_ == ChordRecognitionMode::Easy) {
                current_chord_.root = bass_pc;
                current_chord_.bass = bass_pc;
                current_chord_.quality = ChordQuality::Major;
                current_chord_.valid = true;
            }
            return;
        }

        // Exact template match across all 12 candidate roots, starting from bass_pc
        // so symmetric chords (e.g. Augmented) naturally resolve to the played bass root.
        for (const auto& tmpl : kTemplates) {
            for (uint8_t offset = 0u; offset < 12u; ++offset) {
                const uint8_t cand_root = static_cast<uint8_t>((bass_pc + offset) % 12u);
                if (rotate_right_12(pc_mask, cand_root) == tmpl.mask) {
                    current_chord_.root = cand_root;
                    current_chord_.bass = bass_pc;
                    current_chord_.quality = tmpl.quality;
                    current_chord_.valid = true;
                    return;
                }
            }
        }

        // Fallback for extended voicings (e.g. add9 / 11th): match subset against 4-note & 3-note templates.
        if (pc_count >= 4u) {
            for (std::size_t i = 0u; i < 8u; ++i) {
                const auto& tmpl = kTemplates[i];
                for (uint8_t offset = 0u; offset < 12u; ++offset) {
                    const uint8_t cand_root = static_cast<uint8_t>((bass_pc + offset) % 12u);
                    const uint16_t rot = rotate_right_12(pc_mask, cand_root);
                    if ((rot & tmpl.mask) == tmpl.mask) {
                        current_chord_.root = cand_root;
                        current_chord_.bass = bass_pc;
                        current_chord_.quality = tmpl.quality;
                        current_chord_.valid = true;
                        return;
                    }
                }
            }
        }
    }

    uint8_t split_note_ = 59u; ///< B3 default StyleDrive split (notes <= B3 = chord zone, >= C4 = synth).
    bool hold_enabled_ = true;
    bool sustain_down_ = false;
    ChordRecognitionMode mode_ = ChordRecognitionMode::Fingered;

    std::array<uint64_t, 2> active_notes_{0u, 0u};
    std::array<uint64_t, 2> sustained_notes_{0u, 0u};
    uint16_t held_pitch_mask_ = 0u;
    Chord current_chord_{};
};

} // namespace arranger::arranger
