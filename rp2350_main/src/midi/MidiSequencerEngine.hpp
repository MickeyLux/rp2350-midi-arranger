#pragma once

#include <cstddef>
#include <cstdint>
#include "ActiveNoteTracker.hpp"
#include "DeliveryHeap.hpp"
#include "Humanizer.hpp"
#include "LockFreeRingBuffer.hpp"
#include "TempoAccumulator.hpp"
#include "UartMidiOut.hpp"

namespace arranger::midi {

/**
 * @brief Compact RAM-resident MIDI event representation for style/song playback.
 */
struct RamMidiEvent {
    uint32_t tick = 0;       ///< Event tick relative to section start.
    uint32_t gate_ticks = 0; ///< Note duration in ticks (0 for explicit Note Off).
    uint8_t status = 0;      ///< MIDI status byte.
    uint8_t data1 = 0;       ///< First data byte.
    uint8_t data2 = 0;       ///< Second data byte.
    uint8_t track = 0;       ///< Arranger track index.
};

/**
 * @brief View over a contiguous RAM-resident style section event buffer.
 */
struct SectionPatternView {
    const RamMidiEvent* events = nullptr;
    std::size_t event_count = 0;
    uint32_t length_ticks = 0;
};

/**
 * @brief Control commands sent from Core 1 (UI/Arranger) to Core 0 (Sequencer).
 */
struct SequencerCommand {
    enum class Type : uint8_t {
        Play,
        Stop,
        QueueSection,
        SetBpm,
        SetHumanizeTrack,
        AllNotesOff
    };

    Type type = Type::Stop;
    uint32_t arg0 = 0;
    uint32_t arg1 = 0;
};

/**
 * @brief Core 0 real-time MIDI playback engine operating strictly from SRAM.
 */
class MidiSequencerEngine {
public:
    static constexpr std::size_t kDeliveryCapacity = 256;
    static constexpr std::size_t kCommandCapacity = 64;

    void init(UartMidiOut& midi_out, uint32_t ppqn = 480, double bpm = 120.0) noexcept;
    void set_active_section(const SectionPatternView& section) noexcept;
    bool post_command(const SequencerCommand& command) noexcept;
    void on_tick(uint64_t now_us) noexcept;
    void drain_due_events(uint64_t now_us) noexcept;

private:
    UartMidiOut* midi_out_ = nullptr;
    TempoAccumulator tempo_{};
    Humanizer humanizer_{};
    ActiveNoteTracker notes_{};
    DeliveryHeap<kDeliveryCapacity> delivery_heap_{};
    LockFreeRingBuffer<SequencerCommand, kCommandCapacity> commands_{};

    SectionPatternView active_section_{};
    SectionPatternView pending_section_{};
    bool has_pending_section_ = false;
    bool playing_ = false;
    std::size_t event_cursor_ = 0;
};

} // namespace arranger::midi
