#pragma once

#include <cstdint>
#include "ChordDetector.hpp"
#include "storage/StyleFormat.hpp"

namespace arranger::arranger {

/**
 * @brief Real-time Yamaha CASM note transposition engine (NTR, NTT, Note Limits, RTR).
 */
class NoteTransposer {
public:
    /**
     * @brief Transposes a pattern note according to track CASM rules and target chord.
     * @param source_note Original MIDI note from the style pattern.
     * @param rule Track CASM transposition rule.
     * @param chord Active chord (from live MIDI IN or SongSequencer).
     * @return Transposed MIDI note clamped within rule.note_low..rule.note_high.
     */
    static uint8_t transpose_note(
        uint8_t source_note,
        const storage::CasmTrackRule& rule,
        const Chord& chord) noexcept {
        if (rule.ntr == storage::NoteTranspositionRule::RootFixed ||
            rule.ntt == storage::NoteTranspositionTable::Bypass ||
            !chord.valid) {
            return source_note;
        }

        const int32_t root_delta =
            static_cast<int32_t>(chord.root) - static_cast<int32_t>(rule.source_root);
        int32_t note = static_cast<int32_t>(source_note) + root_delta;

        // Fold into configured octave note limits
        while (note < static_cast<int32_t>(rule.note_low)) {
            note += 12;
        }
        while (note > static_cast<int32_t>(rule.note_high)) {
            note -= 12;
        }

        if (note < 0) {
            note = 0;
        } else if (note > 127) {
            note = 127;
        }
        return static_cast<uint8_t>(note);
    }
};

} // namespace arranger::arranger
