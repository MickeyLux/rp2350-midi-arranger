#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include "ActiveNoteTracker.hpp"
#include "DeliveryHeap.hpp"
#include "Humanizer.hpp"
#include "LockFreeRingBuffer.hpp"
#include "TempoAccumulator.hpp"
#include "UartMidiOut.hpp"
#include "arranger/ChordDetector.hpp"
#include "arranger/NoteTransposer.hpp"
#include "storage/StyleFormat.hpp"

namespace arranger::midi {

using storage::RamMidiEvent;

/**
 * @brief View over a contiguous RAM-resident style section event buffer.
 */
struct SectionPatternView {
    const RamMidiEvent* events = nullptr;
    std::size_t event_count = 0u;
    uint32_t length_ticks = 0u;
};

/**
 * @brief Control commands sent from Core 1 (UI/Arranger) to Core 0 (Sequencer).
 */
struct SequencerCommand {
    enum class Type : uint8_t {
        Play,
        Stop,
        QueueSection,
        SetBpm,             ///< arg0 = BPM * 100 (fixed-point hundredths)
        SetHumanizeTrack,   ///< arg0 = track (0..15), arg1 = (enabled<<24)|(vel_jit<<16)|(timing_ms)
        AllNotesOff,
        SetGroupMute,       ///< arg0 = TrackGroup (0..4), arg1 = 0/1
        SetGroupSolo,       ///< arg0 = TrackGroup (0..4), arg1 = 0/1
        SetGroupLevel       ///< arg0 = TrackGroup (0..4), arg1 = velocity scale percent (0..127)
    };

    Type type = Type::Stop;
    uint32_t arg0 = 0u;
    uint32_t arg1 = 0u;
};

/**
 * @brief Core 0 real-time MIDI playback engine operating strictly from SRAM.
 *
 * Drives deterministic 24-PPQN MIDI Clock (0xF8), Yamaha CASM transposition via
 * NoteTransposer, 5-encoder TrackGroup mute/solo/level control across all 8 internal
 * style tracks, per-track Humanizer lookahead, and DeliveryHeap scheduling.
 */
class MidiSequencerEngine {
public:
    static constexpr std::size_t kDeliveryCapacity = 256u;
    static constexpr std::size_t kCommandCapacity = 64u;
    static constexpr uint32_t kMaxCatchupTicks = 16u;

    void init(UartMidiOut& midi_out, uint32_t ppqn = 480u, double bpm = 120.0) noexcept {
        midi_out_ = &midi_out;
        tempo_.configure(ppqn, bpm);
        humanizer_.seed(0x9E37'79B9u);
        notes_.clear();
        delivery_heap_.clear();
        commands_.clear();

        active_section_ = SectionPatternView{};
        pending_section_ = SectionPatternView{};
        has_pending_section_ = false;
        playing_ = false;
        event_cursor_ = 0u;
        section_tick_ = 0u;
        next_tick_us_ = 0u;
        last_tick_duration_us_ = 1000u;

        init_default_rules();
        group_mute_.fill(false);
        group_solo_.fill(false);
        group_level_pct_.fill(100u);

        active_chord_ = arranger::Chord{};
        active_chord_.root = 0u; // C
        active_chord_.bass = 0u;
        active_chord_.valid = true;
    }

    void set_style_rules(
        const std::array<storage::CasmTrackRule, storage::kStyleTrackCount>& rules) noexcept {
        track_rules_ = rules;
    }

    void set_chord(const arranger::Chord& chord) noexcept {
        active_chord_ = chord;
    }

    void set_active_section(const SectionPatternView& section) noexcept {
        active_section_ = section;
        event_cursor_ = 0u;
        section_tick_ = 0u;
    }

    void queue_next_section(const SectionPatternView& section) noexcept {
        pending_section_ = section;
        has_pending_section_ = true;
    }

    bool post_command(const SequencerCommand& command) noexcept {
        return commands_.push(command);
    }

    void set_group_mute(storage::TrackGroup group, bool muted) noexcept {
        const std::size_t idx = static_cast<std::size_t>(group);
        if (idx < storage::kTrackGroupCount) {
            group_mute_[idx] = muted;
            if (muted) {
                flush_muted_group_voices(group);
            }
        }
    }

    void set_group_solo(storage::TrackGroup group, bool soloed) noexcept {
        const std::size_t idx = static_cast<std::size_t>(group);
        if (idx < storage::kTrackGroupCount) {
            group_solo_[idx] = soloed;
            flush_inaudible_voices();
        }
    }

    void set_group_level_pct(storage::TrackGroup group, uint8_t level_pct) noexcept {
        const std::size_t idx = static_cast<std::size_t>(group);
        if (idx < storage::kTrackGroupCount) {
            group_level_pct_[idx] = (level_pct > 127u) ? 127u : level_pct;
        }
    }

    bool is_group_audible(storage::TrackGroup group) const noexcept {
        const std::size_t idx = static_cast<std::size_t>(group);
        if (idx >= storage::kTrackGroupCount) {
            return false;
        }
        bool any_solo = false;
        for (bool s : group_solo_) {
            if (s) {
                any_solo = true;
                break;
            }
        }
        return any_solo ? group_solo_[idx] : !group_mute_[idx];
    }

    /**
     * @brief Processes pending Core 1 commands, advances tempo ticks up to @p now_us,
     *        and flushes all due MIDI events to UART0.
     */
    void step(uint64_t now_us) noexcept {
        process_commands(now_us);

        if (playing_) {
            if (next_tick_us_ == 0u) {
                next_tick_us_ = now_us;
            }
            uint32_t ticks = 0u;
            while (now_us >= next_tick_us_ && ticks < kMaxCatchupTicks) {
                const uint64_t tick_time = next_tick_us_;
                on_tick(tick_time);
                next_tick_us_ = tick_time + static_cast<uint64_t>(last_tick_duration_us_);
                ++ticks;
            }
            if (now_us > next_tick_us_) {
                // Prevent runaway catch-up after an intentional Flash lockout pause.
                next_tick_us_ = now_us + static_cast<uint64_t>(last_tick_duration_us_);
            }
        }

        drain_due_events(now_us);
        if (midi_out_ != nullptr) {
            midi_out_->flush();
        }
    }

    /**
     * @brief Advances playback by exactly one internal PPQN tick at timestamp @p now_us.
     */
    void on_tick(uint64_t now_us) noexcept {
        if (!playing_ || midi_out_ == nullptr) {
            return;
        }

        bool emit_clock = false;
        last_tick_duration_us_ = tempo_.advance_tick(emit_clock);
        if (emit_clock) {
            (void)midi_out_->send_realtime(0xF8u);
        }

        if (active_section_.events != nullptr && active_section_.length_ticks > 0u) {
            while (event_cursor_ < active_section_.event_count &&
                   active_section_.events[event_cursor_].tick <= section_tick_) {
                schedule_pattern_event(active_section_.events[event_cursor_], now_us);
                ++event_cursor_;
            }

            ++section_tick_;
            if (section_tick_ >= active_section_.length_ticks) {
                section_tick_ = 0u;
                event_cursor_ = 0u;
                if (has_pending_section_) {
                    active_section_ = pending_section_;
                    has_pending_section_ = false;
                }
            }
        }
    }

    /**
     * @brief Emits every scheduled event in DeliveryHeap whose timestamp <= @p now_us.
     */
    void drain_due_events(uint64_t now_us) noexcept {
        if (midi_out_ == nullptr) {
            return;
        }
        while (!delivery_heap_.empty() && delivery_heap_.top().fire_at_us <= now_us) {
            const ScheduledMidiEvent ev = delivery_heap_.pop();
            (void)midi_out_->send_message(ev.status, ev.data1, ev.data2, ev.length);

            const uint8_t hi = static_cast<uint8_t>(ev.status & 0xF0u);
            const uint8_t ch = static_cast<uint8_t>(ev.status & 0x0Fu);
            if (hi == 0x90u && ev.data2 > 0u) {
                const uint8_t trk = (ch >= 8u && ch <= 15u) ? static_cast<uint8_t>(ch - 8u) : 0u;
                (void)notes_.note_on(ch, ev.data1, ev.data1, trk, ev.data2);
            } else if (hi == 0x80u || (hi == 0x90u && ev.data2 == 0u)) {
                notes_.note_off(ch, ev.data1);
            }
        }
    }

    void all_notes_off() noexcept {
        delivery_heap_.clear();
        if (midi_out_ == nullptr) {
            notes_.clear();
            return;
        }
        notes_.flush_all([this](uint8_t ch, uint8_t note) noexcept {
            (void)midi_out_->send_message(static_cast<uint8_t>(0x80u | ch), note, 0u, 3u);
        });
        midi_out_->reset_running_status();
    }

    bool is_playing() const noexcept { return playing_; }
    uint32_t section_tick() const noexcept { return section_tick_; }
    Humanizer& humanizer() noexcept { return humanizer_; }

private:
    void init_default_rules() noexcept {
        for (std::size_t i = 0; i < storage::kStyleTrackCount; ++i) {
            const uint8_t ch = static_cast<uint8_t>(8u + i);
            auto& r = track_rules_[i];
            r.source_channel = ch;
            r.dest_channel = ch;
            r.source_root = 0u;
            r.group = storage::default_track_group_for_channel(ch);
            r.ntr = (r.group == storage::TrackGroup::Drums)
                        ? storage::NoteTranspositionRule::RootFixed
                        : storage::NoteTranspositionRule::RootTrans;
            r.ntt = (r.group == storage::TrackGroup::Drums)
                        ? storage::NoteTranspositionTable::Bypass
                        : storage::NoteTranspositionTable::Chord;
            r.note_low = 0u;
            r.note_high = 127u;
        }
    }

    void process_commands(uint64_t now_us) noexcept {
        SequencerCommand cmd{};
        while (commands_.pop(cmd)) {
            switch (cmd.type) {
                case SequencerCommand::Type::Play:
                    if (!playing_) {
                        tempo_.reset();
                        section_tick_ = 0u;
                        event_cursor_ = 0u;
                        next_tick_us_ = now_us;
                        playing_ = true;
                        if (midi_out_ != nullptr) {
                            (void)midi_out_->send_realtime(0xFAu); // MIDI Start
                        }
                    }
                    break;

                case SequencerCommand::Type::Stop:
                    playing_ = false;
                    all_notes_off();
                    if (midi_out_ != nullptr) {
                        (void)midi_out_->send_realtime(0xFCu); // MIDI Stop
                    }
                    break;

                case SequencerCommand::Type::QueueSection:
                    // Caller sets pending section view via queue_next_section() before posting if needed.
                    break;

                case SequencerCommand::Type::SetBpm:
                    if (cmd.arg0 > 0u) {
                        tempo_.set_bpm(static_cast<double>(cmd.arg0) / 100.0);
                    }
                    break;

                case SequencerCommand::Type::SetHumanizeTrack: {
                    HumanizeTrackConfig cfg{};
                    cfg.enabled = ((cmd.arg1 >> 24u) & 1u) != 0u;
                    cfg.max_velocity_jitter = static_cast<uint8_t>((cmd.arg1 >> 16u) & 0x7Fu);
                    cfg.max_timing_jitter_us = static_cast<int32_t>(cmd.arg1 & 0xFFFFu) * 1000;
                    humanizer_.set_track_config(static_cast<uint8_t>(cmd.arg0), cfg);
                    break;
                }

                case SequencerCommand::Type::AllNotesOff:
                    all_notes_off();
                    break;

                case SequencerCommand::Type::SetGroupMute:
                    if (cmd.arg0 < storage::kTrackGroupCount) {
                        set_group_mute(static_cast<storage::TrackGroup>(cmd.arg0), cmd.arg1 != 0u);
                    }
                    break;

                case SequencerCommand::Type::SetGroupSolo:
                    if (cmd.arg0 < storage::kTrackGroupCount) {
                        set_group_solo(static_cast<storage::TrackGroup>(cmd.arg0), cmd.arg1 != 0u);
                    }
                    break;

                case SequencerCommand::Type::SetGroupLevel:
                    if (cmd.arg0 < storage::kTrackGroupCount) {
                        set_group_level_pct(
                            static_cast<storage::TrackGroup>(cmd.arg0),
                            static_cast<uint8_t>(cmd.arg1));
                    }
                    break;
            }
        }
    }

    void schedule_pattern_event(const RamMidiEvent& ev, uint64_t now_us) noexcept {
        const uint8_t hi = static_cast<uint8_t>(ev.status & 0xF0u);
        const std::size_t trk_idx = (ev.track < storage::kStyleTrackCount) ? ev.track : 0u;
        const storage::CasmTrackRule& rule = track_rules_[trk_idx];
        const uint8_t dst_ch = static_cast<uint8_t>(rule.dest_channel & 0x0Fu);

        if (hi == 0x90u && ev.data2 > 0u) {
            if (!is_group_audible(rule.group)) {
                return;
            }
            const uint8_t level_pct = group_level_pct_[static_cast<std::size_t>(rule.group)];
            if (level_pct == 0u) {
                return;
            }

            const uint8_t note = arranger::NoteTransposer::transpose_note(ev.data1, rule, active_chord_);
            uint32_t scaled_vel = (static_cast<uint32_t>(ev.data2) * static_cast<uint32_t>(level_pct)) / 100u;
            if (scaled_vel == 0u) {
                scaled_vel = 1u;
            } else if (scaled_vel > 127u) {
                scaled_vel = 127u;
            }

            uint64_t fire_at_us = now_us;
            uint8_t final_vel = static_cast<uint8_t>(scaled_vel);
            humanizer_.humanize_note_on(
                ev.track,
                static_cast<uint8_t>(scaled_vel),
                now_us,
                fire_at_us,
                final_vel);

            (void)delivery_heap_.push(ScheduledMidiEvent{
                fire_at_us,
                static_cast<uint8_t>(0x90u | dst_ch),
                note,
                final_vel,
                3u
            });

            if (ev.gate_ticks > 0u) {
                const uint64_t gate_us =
                    static_cast<uint64_t>(ev.gate_ticks) * static_cast<uint64_t>(last_tick_duration_us_);
                (void)delivery_heap_.push(ScheduledMidiEvent{
                    fire_at_us + gate_us,
                    static_cast<uint8_t>(0x80u | dst_ch),
                    note,
                    0u,
                    3u
                });
            }
            return;
        }

        // Non-Note-On channel events (CC, Program Change, Pitch Bend, explicit Note Off)
        const uint8_t msg_len = (hi == 0xC0u || hi == 0xD0u) ? 2u : 3u;
        (void)delivery_heap_.push(ScheduledMidiEvent{
            now_us,
            static_cast<uint8_t>(hi | dst_ch),
            ev.data1,
            ev.data2,
            msg_len
        });
    }

    void flush_muted_group_voices(storage::TrackGroup group) noexcept {
        if (midi_out_ == nullptr) {
            return;
        }
        for (std::size_t t = 0; t < storage::kStyleTrackCount; ++t) {
            if (track_rules_[t].group == group) {
                notes_.flush_track(static_cast<uint8_t>(t), [this](uint8_t ch, uint8_t note) noexcept {
                    (void)midi_out_->send_message(static_cast<uint8_t>(0x80u | ch), note, 0u, 3u);
                });
            }
        }
    }

    void flush_inaudible_voices() noexcept {
        if (midi_out_ == nullptr) {
            return;
        }
        for (std::size_t t = 0; t < storage::kStyleTrackCount; ++t) {
            if (!is_group_audible(track_rules_[t].group)) {
                notes_.flush_track(static_cast<uint8_t>(t), [this](uint8_t ch, uint8_t note) noexcept {
                    (void)midi_out_->send_message(static_cast<uint8_t>(0x80u | ch), note, 0u, 3u);
                });
            }
        }
    }

    UartMidiOut* midi_out_ = nullptr;
    TempoAccumulator tempo_{};
    Humanizer humanizer_{};
    ActiveNoteTracker notes_{};
    DeliveryHeap<kDeliveryCapacity> delivery_heap_{};
    LockFreeRingBuffer<SequencerCommand, kCommandCapacity> commands_{};

    std::array<storage::CasmTrackRule, storage::kStyleTrackCount> track_rules_{};
    std::array<bool, storage::kTrackGroupCount> group_mute_{};
    std::array<bool, storage::kTrackGroupCount> group_solo_{};
    std::array<uint8_t, storage::kTrackGroupCount> group_level_pct_{100u, 100u, 100u, 100u, 100u};
    arranger::Chord active_chord_{};

    SectionPatternView active_section_{};
    SectionPatternView pending_section_{};
    bool has_pending_section_ = false;
    bool playing_ = false;
    std::size_t event_cursor_ = 0u;
    uint32_t section_tick_ = 0u;
    uint64_t next_tick_us_ = 0u;
    uint32_t last_tick_duration_us_ = 1000u;
};

} // namespace arranger::midi
