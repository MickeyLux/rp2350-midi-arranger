#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace arranger::midi {

/**
 * @brief Represents one currently sounding voice for RTR and stuck-note protection.
 */
struct ActiveVoice {
    bool active = false;
    uint8_t channel = 0;      ///< Output MIDI channel (0..15).
    uint8_t sounded_note = 0; ///< Transposed MIDI note sent to UART0.
    uint8_t source_note = 0;  ///< Original pattern note before transposition.
    uint8_t track_id = 0;     ///< Arranger track index (0..15).
    uint8_t velocity = 0;     ///< Note On velocity (1..127).
};

/**
 * @brief Fixed-size voice pool tracking active notes with track & source metadata.
 *
 * Enables fast O(N) flushing on section switches, mute, panic, and Yamaha CASM
 * Retrigger Rules (RTR: Stop, Pitch Shift, Retrigger) on chord changes.
 */
class ActiveNoteTracker {
public:
    static constexpr std::size_t kMaxVoices = 64;

    /**
     * @brief Records a sounding Note On event.
     */
    bool note_on(
        uint8_t channel,
        uint8_t sounded_note,
        uint8_t source_note,
        uint8_t track_id,
        uint8_t velocity) noexcept {
        for (auto& voice : voices_) {
            if (!voice.active) {
                voice.active = true;
                voice.channel = static_cast<uint8_t>(channel & 0x0Fu);
                voice.sounded_note = static_cast<uint8_t>(sounded_note & 0x7Fu);
                voice.source_note = static_cast<uint8_t>(source_note & 0x7Fu);
                voice.track_id = track_id;
                voice.velocity = (velocity == 0u) ? 1u : static_cast<uint8_t>(velocity & 0x7Fu);
                return true;
            }
        }
        return false;
    }

    /**
     * @brief Marks a sounding note inactive by channel and sounded note number.
     */
    void note_off(uint8_t channel, uint8_t sounded_note) noexcept {
        const uint8_t ch = static_cast<uint8_t>(channel & 0x0Fu);
        const uint8_t note = static_cast<uint8_t>(sounded_note & 0x7Fu);
        for (auto& voice : voices_) {
            if (voice.active && voice.channel == ch && voice.sounded_note == note) {
                voice.active = false;
                return;
            }
        }
    }

    /** @brief Clears all voice entries without emitting Note Off messages. */
    void clear() noexcept {
        for (auto& voice : voices_) {
            voice.active = false;
        }
    }

    /**
     * @brief Emits Note Off for every active voice belonging to a specific track.
     */
    template <typename EmitNoteOff>
    void flush_track(uint8_t track_id, EmitNoteOff&& emit) noexcept {
        for (auto& voice : voices_) {
            if (voice.active && voice.track_id == track_id) {
                voice.active = false;
                emit(voice.channel, voice.sounded_note);
            }
        }
    }

    /**
     * @brief Emits Note Off for all currently active voices across all tracks.
     */
    template <typename EmitNoteOff>
    void flush_all(EmitNoteOff&& emit) noexcept {
        for (auto& voice : voices_) {
            if (voice.active) {
                voice.active = false;
                emit(voice.channel, voice.sounded_note);
            }
        }
    }

private:
    std::array<ActiveVoice, kMaxVoices> voices_{};
};

} // namespace arranger::midi
