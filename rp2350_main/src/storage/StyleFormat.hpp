#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace arranger::storage {

/**
 * @brief Logical 5-encoder track groups on the RP2040 front panel.
 *
 * Maps Yamaha 8-channel styles (MIDI channels 9-16, 0-based 8..15) onto the
 * 5 dedicated hardware encoders while preserving all 8 individual MIDI channels
 * internally for faithful CASM transposition and MIDI output:
 * - Drums : Ch 9  (Rhythm 1 / Perc) + Ch 10 (Rhythm 2 / Main Drums)
 * - Bass  : Ch 11 (Bass)
 * - Acc1  : Ch 12 (Chord 1) + Ch 13 (Chord 2)
 * - Acc2  : Ch 14 (Pad)
 * - Acc3  : Ch 15 (Phrase 1) + Ch 16 (Phrase 2)
 */
enum class TrackGroup : uint8_t {
    Drums = 0,
    Bass = 1,
    Acc1 = 2,
    Acc2 = 3,
    Acc3 = 4
};

static constexpr std::size_t kTrackGroupCount = 5u;
static constexpr std::size_t kStyleTrackCount = 8u;
static constexpr std::size_t kStyleSectionCount = 16u;

/**
 * @brief Returns the default front-panel TrackGroup for a 0-based MIDI channel (0..15).
 */
constexpr TrackGroup default_track_group_for_channel(uint8_t midi_channel) noexcept {
    switch (midi_channel & 0x0Fu) {
        case 8u:  // Ch 9  (Sub-Rhythm / Percussion)
        case 9u:  // Ch 10 (Main Drums)
            return TrackGroup::Drums;
        case 10u: // Ch 11 (Bass)
            return TrackGroup::Bass;
        case 11u: // Ch 12 (Chord 1)
        case 12u: // Ch 13 (Chord 2)
            return TrackGroup::Acc1;
        case 13u: // Ch 14 (Pad)
            return TrackGroup::Acc2;
        case 14u: // Ch 15 (Phrase 1)
        case 15u: // Ch 16 (Phrase 2)
            return TrackGroup::Acc3;
        default:
            return TrackGroup::Acc1;
    }
}

/**
 * @brief Yamaha CASM Note Transposition Rule (NTR).
 */
enum class NoteTranspositionRule : uint8_t {
    RootTrans = 0,
    RootFixed = 1,
    Guitar = 2
};

/**
 * @brief Yamaha CASM Note Transposition Table (NTT).
 */
enum class NoteTranspositionTable : uint8_t {
    Bypass = 0,
    Melody,
    Chord,
    BassOn,
    HarmonicMinor,
    MelodicMinor
};

/**
 * @brief Yamaha CASM Retrigger Rule (RTR) applied when a chord changes mid-note.
 */
enum class RetriggerRule : uint8_t {
    Stop = 0,
    PitchShift,
    PitchShiftToRoot,
    Retrigger,
    RetriggerToRoot,
    NoteGenerator
};

/**
 * @brief Standard 16 style section slots covering Yamaha SFF1/SFF2 styles.
 */
enum class StyleSectionId : uint8_t {
    IntroA = 0,
    IntroB,
    IntroC,
    MainA,
    MainB,
    MainC,
    MainD,
    FillAA,
    FillBB,
    FillCC,
    FillDD,
    Break,
    EndingA,
    EndingB,
    EndingC,
    Reserved
};

/**
 * @brief Compact RAM-resident MIDI event representation for style/song playback.
 */
struct RamMidiEvent {
    uint32_t tick = 0u;       ///< Event tick relative to section start.
    uint32_t gate_ticks = 0u; ///< Note duration in ticks (0 for non-Note-On / explicit Note Off).
    uint8_t status = 0u;      ///< MIDI status byte (including channel nibble).
    uint8_t data1 = 0u;       ///< First data byte (note / CC / program).
    uint8_t data2 = 0u;       ///< Second data byte (velocity / value).
    uint8_t track = 0u;       ///< Style track index (0..7) matching StyleHeader::track_rules.
};

/**
 * @brief Slice descriptor locating a section's events inside a contiguous RamMidiEvent arena.
 */
struct StyleSectionSlice {
    uint32_t event_offset = 0u; ///< First event index in the shared RamMidiEvent buffer.
    uint32_t event_count = 0u;  ///< Number of events belonging to this section.
    uint32_t length_ticks = 0u; ///< Total musical length of the section in PPQN ticks.
};

/**
 * @brief Per-track CASM transposition, channel routing, and front-panel group metadata.
 */
struct CasmTrackRule {
    uint8_t source_channel = 0u;
    uint8_t dest_channel = 0u;
    uint8_t source_root = 0u;  ///< Default 0 = C.
    uint8_t source_chord = 0u; ///< Default 0 = Major / CM7.
    NoteTranspositionRule ntr = NoteTranspositionRule::RootTrans;
    NoteTranspositionTable ntt = NoteTranspositionTable::Chord;
    RetriggerRule rtr = RetriggerRule::PitchShift;
    uint8_t note_low = 0u;
    uint8_t note_high = 127u;
    TrackGroup group = TrackGroup::Acc1;
};

/**
 * @brief Binary header stored at the beginning of each Flash/RAM style slot.
 */
struct StyleHeader {
    uint32_t magic = 0x5354'5931u; ///< 'STY1'
    uint32_t crc32 = 0u;
    char name[24]{};
    uint16_t default_bpm = 120u;
    uint16_t ppqn = 480u;
    uint16_t section_mask = 0u;     ///< Bitmask of populated StyleSectionId slots.
    uint8_t time_sig_num = 4u;
    uint8_t time_sig_den = 4u;
    std::array<CasmTrackRule, kStyleTrackCount> track_rules{};
};

} // namespace arranger::storage
