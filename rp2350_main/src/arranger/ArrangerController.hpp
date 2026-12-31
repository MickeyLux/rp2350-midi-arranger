#pragma once

#include <cstdint>
#include "ChordDetector.hpp"
#include "NoteTransposer.hpp"
#include "SongSequencer.hpp"

namespace arranger::arranger {

/**
 * @brief Top-level operating modes of the RP2350 MIDI Arranger.
 */
enum class OperatingMode : uint8_t {
    LiveStyle = 0, ///< Real-time style playback with live chord recognition.
    SongArranger,  ///< Pre-programmed chord/structure song mode + Guitar Solo Mode.
    SmfPlayer,     ///< Linear Standard MIDI File (.mid) playback.
    SysExUtility   ///< SysEx dump capture and restore (.syx / optional .mid).
};

/**
 * @brief High-level Core 1 coordinator linking UI events, storage, and Core 0 engine.
 */
class ArrangerController {
public:
    void set_mode(OperatingMode mode) noexcept { mode_ = mode; }
    OperatingMode mode() const noexcept { return mode_; }

private:
    OperatingMode mode_ = OperatingMode::LiveStyle;
    ChordDetector chord_detector_{};
    SongSequencer song_sequencer_{};
};

} // namespace arranger::arranger
