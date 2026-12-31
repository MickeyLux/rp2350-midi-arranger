#pragma once

#include <array>
#include <cstdint>

namespace arranger::storage {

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
 * @brief Per-track CASM transposition and channel metadata.
 */
struct CasmTrackRule {
    uint8_t source_channel = 0;
    uint8_t dest_channel = 0;
    uint8_t source_root = 0;  ///< Default 0 = C.
    uint8_t source_chord = 0; ///< Default 0 = Major / CM7.
    NoteTranspositionRule ntr = NoteTranspositionRule::RootTrans;
    NoteTranspositionTable ntt = NoteTranspositionTable::Chord;
    RetriggerRule rtr = RetriggerRule::PitchShift;
    uint8_t note_low = 0;
    uint8_t note_high = 127;
};

/**
 * @brief Binary header stored at the beginning of each Flash/RAM style slot.
 */
struct StyleHeader {
    uint32_t magic = 0x5354'5931u; ///< 'STY1'
    uint32_t crc32 = 0;
    char name[24]{};
    uint16_t default_bpm = 120;
    uint16_t ppqn = 480;
    uint16_t section_mask = 0;     ///< Bitmask of populated StyleSectionId slots.
    uint8_t time_sig_num = 4;
    uint8_t time_sig_den = 4;
    std::array<CasmTrackRule, 8> track_rules{};
};

} // namespace arranger::storage
