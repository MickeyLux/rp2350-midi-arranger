#pragma once

#include <array>
#include <cstdint>
#include "ChordDetector.hpp"
#include "midi/UartMidiIn.hpp"

namespace arranger::arranger {

/**
 * @brief Routing decision produced by MidiSplitRouter for each inbound MIDI message.
 */
struct MidiRouteResult {
    bool forward_thru = false;       ///< Forward this message to MIDI OUT (upper zone / other channels / CCs).
    bool chord_changed = false;      ///< ChordDetector produced a changed Chord state.
    bool trigger_sync_start = false; ///< Sync-Start was armed and a valid chord just arrived.
};

/**
 * @brief StyleDrive-style MIDI split router connecting Synth MIDI OUT -> Arranger -> Synth MIDI IN.
 *
 * On the configured @c chord_channel_ (or Omni = 0xFF):
 * - Notes <= split_note are routed exclusively to ChordDetector (filtered from Soft-Thru so
 *   left-hand chord grips do not trigger the synth's right-hand lead voice).
 * - Notes > split_note pass through directly to MIDI OUT when Soft-Thru is enabled.
 * - Tracks forwarded notes on a 128-bit mask so Note Offs are still forwarded cleanly even
 *   if the split point is changed mid-note (zero stuck notes).
 * - Sustain pedal (CC 64) updates ChordDetector AND forwards to Soft-Thru for right-hand play.
 */
class MidiSplitRouter {
public:
    static constexpr uint8_t kOmniChannel = 0xFFu;

    void init(
        uint8_t chord_channel = 0u,
        uint8_t split_note = 59u,
        bool soft_thru = true,
        bool hold_enabled = true,
        ChordRecognitionMode mode = ChordRecognitionMode::Fingered) noexcept {
        chord_channel_ = (chord_channel <= 15u || chord_channel == kOmniChannel) ? chord_channel : 0u;
        soft_thru_enabled_ = soft_thru;
        sync_start_armed_ = false;
        thru_active_notes_ = {0u, 0u};
        detector_.reset();
        detector_.set_split_note(split_note);
        detector_.set_hold_enabled(hold_enabled);
        detector_.set_mode(mode);
    }

    void set_chord_channel(uint8_t channel) noexcept {
        chord_channel_ = (channel <= 15u || channel == kOmniChannel) ? channel : 0u;
    }

    void set_split_note(uint8_t split_note) noexcept { detector_.set_split_note(split_note); }
    void set_soft_thru(bool enabled) noexcept { soft_thru_enabled_ = enabled; }
    void set_hold_enabled(bool enabled) noexcept { detector_.set_hold_enabled(enabled); }
    void set_mode(ChordRecognitionMode mode) noexcept { detector_.set_mode(mode); }
    void set_sync_start_armed(bool armed) noexcept { sync_start_armed_ = armed; }

    uint8_t chord_channel() const noexcept { return chord_channel_; }
    uint8_t split_note() const noexcept { return detector_.split_note(); }
    bool soft_thru_enabled() const noexcept { return soft_thru_enabled_; }
    bool hold_enabled() const noexcept { return detector_.hold_enabled(); }
    bool sync_start_armed() const noexcept { return sync_start_armed_; }

    const Chord& current_chord() const noexcept { return detector_.current_chord(); }
    ChordDetector& detector() noexcept { return detector_; }
    const ChordDetector& detector() const noexcept { return detector_; }

    void reset() noexcept {
        detector_.reset();
        thru_active_notes_ = {0u, 0u};
        sync_start_armed_ = false;
    }

    /**
     * @brief Processes one inbound MIDI channel message and returns the routing action.
     */
    MidiRouteResult route(const midi::InboundMidiMessage& msg) noexcept {
        MidiRouteResult res{};
        if (msg.length == 0u || msg.status < 0x80u || msg.status >= 0xF0u) {
            return res;
        }

        const uint8_t hi = static_cast<uint8_t>(msg.status & 0xF0u);
        const uint8_t ch = static_cast<uint8_t>(msg.status & 0x0Fu);
        const bool is_chord_ch = (chord_channel_ == kOmniChannel) || (ch == chord_channel_);

        if (!is_chord_ch) {
            res.forward_thru = soft_thru_enabled_;
            return res;
        }

        const bool is_note_on = (hi == 0x90u && msg.data2 > 0u);
        const bool is_note_off = (hi == 0x80u) || (hi == 0x90u && msg.data2 == 0u);

        if (is_note_on) {
            const uint8_t note = static_cast<uint8_t>(msg.data1 & 0x7Fu);
            if (note <= detector_.split_note()) {
                const Chord before = detector_.current_chord();
                detector_.note_on(note);
                const Chord& after = detector_.current_chord();
                res.chord_changed = (after != before);
                if (sync_start_armed_ && after.valid) {
                    res.trigger_sync_start = true;
                    sync_start_armed_ = false;
                }
                res.forward_thru = false; // Consumed by chord recognition zone
            } else {
                if (soft_thru_enabled_) {
                    set_thru_bit(note);
                    res.forward_thru = true;
                }
            }
            return res;
        }

        if (is_note_off) {
            const uint8_t note = static_cast<uint8_t>(msg.data1 & 0x7Fu);
            const Chord before = detector_.current_chord();
            detector_.note_off(note);
            res.chord_changed = (detector_.current_chord() != before);

            if (test_thru_bit(note)) {
                clear_thru_bit(note);
                res.forward_thru = true; // Always release previously forwarded upper-zone notes
            } else if (note > detector_.split_note()) {
                res.forward_thru = soft_thru_enabled_;
            }
            return res;
        }

        // Control Change on chord channel: handle Sustain Pedal (CC 64) + All Notes Off (CC 123)
        if (hi == 0xB0u) {
            if (msg.data1 == 64u) {
                const Chord before = detector_.current_chord();
                detector_.set_sustain(msg.data2 >= 64u);
                res.chord_changed = (detector_.current_chord() != before);
            } else if (msg.data1 == 123u) {
                const Chord before = detector_.current_chord();
                detector_.reset();
                thru_active_notes_ = {0u, 0u};
                res.chord_changed = (detector_.current_chord() != before);
            }
        }

        res.forward_thru = soft_thru_enabled_;
        return res;
    }

private:
    void set_thru_bit(uint8_t note) noexcept {
        thru_active_notes_[note >> 6u] |= (1ULL << (note & 63u));
    }

    void clear_thru_bit(uint8_t note) noexcept {
        thru_active_notes_[note >> 6u] &= ~(1ULL << (note & 63u));
    }

    bool test_thru_bit(uint8_t note) const noexcept {
        return ((thru_active_notes_[note >> 6u] >> (note & 63u)) & 1ULL) != 0ULL;
    }

    ChordDetector detector_{};
    uint8_t chord_channel_ = 0u;
    bool soft_thru_enabled_ = true;
    bool sync_start_armed_ = false;
    std::array<uint64_t, 2> thru_active_notes_{0u, 0u};
};

} // namespace arranger::arranger
