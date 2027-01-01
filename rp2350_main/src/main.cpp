#include <atomic>
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "pico/time.h"
#include "arranger/MidiSplitRouter.hpp"
#include "config/BoardConfig.hpp"
#include "display/OledFramebuffer.hpp"
#include "display/Ssd1309Driver.hpp"
#include "display/UiRenderer.hpp"
#include "midi/LockFreeRingBuffer.hpp"
#include "midi/MidiSequencerEngine.hpp"
#include "midi/UartMidiIn.hpp"
#include "midi/UartMidiOut.hpp"
#include "storage/SdStyleImporter.hpp"
#include "storage/SystemConfigStore.hpp"
#include "ui_link/UiLinkHost.hpp"

#if defined(ARRANGER_HW_BRINGUP) && ARRANGER_HW_BRINGUP
#include "diagnostics/HardwareBringup.hpp"
#endif

namespace {

struct RouterCommand {
    enum class Type : uint8_t {
        SetHold,
        SetSyncStart,
        SetSplitNote,
        SetChordChannel,
        SetEasyMode
    };
    Type type = Type::SetHold;
    uint8_t value = 0u;
};

constexpr uint32_t pack_chord(const arranger::arranger::Chord& c) noexcept {
    return (c.valid ? 1u : 0u) |
           (static_cast<uint32_t>(c.root & 0x0Fu) << 8u) |
           (static_cast<uint32_t>(c.bass & 0x0Fu) << 16u) |
           (static_cast<uint32_t>(c.quality) << 24u);
}

constexpr arranger::arranger::Chord unpack_chord(uint32_t raw) noexcept {
    arranger::arranger::Chord c{};
    c.valid = (raw & 1u) != 0u;
    c.root = static_cast<uint8_t>((raw >> 8u) & 0x0Fu);
    c.bass = static_cast<uint8_t>((raw >> 16u) & 0x0Fu);
    c.quality = static_cast<arranger::arranger::ChordQuality>((raw >> 24u) & 0xFFu);
    return c;
}

arranger::midi::UartMidiOut g_midi_out{};
arranger::midi::UartMidiIn g_midi_in{};
arranger::arranger::MidiSplitRouter g_split_router{};
arranger::midi::MidiSequencerEngine g_sequencer{};
arranger::midi::LockFreeRingBuffer<RouterCommand, 32> g_router_cmds{};

std::atomic<bool> g_playing_state{false};
std::atomic<bool> g_sync_start_armed{false};
std::atomic<uint32_t> g_live_chord_packed{0u};

#if defined(ARRANGER_HW_BRINGUP) && ARRANGER_HW_BRINGUP
arranger::midi::LockFreeRingBuffer<arranger::midi::InboundMidiMessage, 32> g_bringup_midi_in_log{};
#endif

void core1_entry() {
    // Core 1 handles Arranger UI state, SSD1309 OLED rendering,
    // Micro-SD FAT32 import/export (with multicore lockout), and UART1 UI link.
    arranger::display::OledFramebuffer framebuffer;
    arranger::display::Ssd1309Driver oled;
    arranger::display::UiRenderer renderer;
    arranger::storage::SdStyleImporter sd_importer;
    arranger::ui_link::UiLinkHost ui_link;

    framebuffer.clear(false);
    oled.init();
    oled.flush(framebuffer);

    sd_importer.init();
    ui_link.init();
    ui_link.request_sync();

#if defined(ARRANGER_HW_BRINGUP) && ARRANGER_HW_BRINGUP
    (void)renderer;
    arranger::diagnostics::HardwareBringup::run_core1_bringup(
        framebuffer, oled, sd_importer, ui_link, g_midi_out, g_bringup_midi_in_log);
#else
    arranger::display::UiViewState view{};
    view.screen = arranger::display::UiScreen::MainLive;
    view.bpm = 120u;
    view.hold_enabled = true;
    view.humanizer_enabled = false;
    if (sd_importer.is_card_present()) {
        view.sd_mounted = sd_importer.mount();
    }

    uint8_t last_steady_leds = 0xFFu;
    uint8_t last_blink_leds = 0xFFu;
    uint32_t last_chord_packed = 0xFFFF'FFFFu;
    bool ui_dirty = true;
    uint64_t next_oled_refresh_us = 0u;

    arranger::protocol::UiFrame ui_frame{};

    auto push_panel_leds = [&]() noexcept {
        using arranger::config::PanelLed;
        const bool playing = g_playing_state.load(std::memory_order_acquire);
        const bool sync_armed = g_sync_start_armed.load(std::memory_order_acquire);

        if (view.playing != playing || view.sync_start_armed != sync_armed) {
            view.playing = playing;
            view.sync_start_armed = sync_armed;
            ui_dirty = true;
        }

        uint8_t steady = 0u;
        uint8_t blink = 0u;
        if (playing) {
            steady = static_cast<uint8_t>(steady | static_cast<uint8_t>(1u << static_cast<uint8_t>(PanelLed::StartStop)));
        }
        if (sync_armed) {
            blink = static_cast<uint8_t>(blink | static_cast<uint8_t>(1u << static_cast<uint8_t>(PanelLed::SyncStart)));
        }
        if (view.hold_enabled) {
            steady = static_cast<uint8_t>(steady | static_cast<uint8_t>(1u << static_cast<uint8_t>(PanelLed::Hold)));
        }

        if (steady != last_steady_leds || blink != last_blink_leds) {
            last_steady_leds = steady;
            last_blink_leds = blink;
            ui_link.send_led_mask(steady, blink);
        }
    };

    push_panel_leds();

    while (true) {
        while (ui_link.poll_frame(ui_frame)) {
            if (ui_frame.type == arranger::protocol::UiMsgType::ButtonEvent) {
                uint8_t btn_idx = 0u;
                arranger::protocol::ButtonAction action = arranger::protocol::ButtonAction::Pressed;
                bool shift_held = false;
                if (arranger::protocol::decode_button_event(ui_frame, btn_idx, action, shift_held)) {
                    using arranger::config::PanelButton;
                    if (action == arranger::protocol::ButtonAction::Pressed) {
                        if (btn_idx == static_cast<uint8_t>(PanelButton::StartStop)) {
                            const bool now_playing = !g_playing_state.load(std::memory_order_acquire);
                            arranger::midi::SequencerCommand cmd{};
                            cmd.type = now_playing
                                           ? arranger::midi::SequencerCommand::Type::Play
                                           : arranger::midi::SequencerCommand::Type::Stop;
                            (void)g_sequencer.post_command(cmd);
                            if (now_playing) {
                                (void)g_router_cmds.push(RouterCommand{RouterCommand::Type::SetSyncStart, 0u});
                            }
                            ui_dirty = true;
                        } else if (btn_idx == static_cast<uint8_t>(PanelButton::SyncStart)) {
                            const bool next_armed = !g_sync_start_armed.load(std::memory_order_acquire);
                            (void)g_router_cmds.push(RouterCommand{
                                RouterCommand::Type::SetSyncStart,
                                static_cast<uint8_t>(next_armed ? 1u : 0u)});
                            ui_dirty = true;
                        } else if (btn_idx == static_cast<uint8_t>(PanelButton::Hold)) {
                            if (shift_held) {
                                // Shift + Hold toggles global Humanizer ON/OFF across all 8 style tracks.
                                view.humanizer_enabled = !view.humanizer_enabled;
                                const uint32_t cfg_word =
                                    (view.humanizer_enabled ? (1u << 24u) : 0u) | (8u << 16u) | 4u;
                                for (uint32_t t = 0u; t < arranger::storage::kStyleTrackCount; ++t) {
                                    (void)g_sequencer.post_command(arranger::midi::SequencerCommand{
                                        arranger::midi::SequencerCommand::Type::SetHumanizeTrack,
                                        t,
                                        cfg_word});
                                }
                            } else {
                                view.hold_enabled = !view.hold_enabled;
                                (void)g_router_cmds.push(RouterCommand{
                                    RouterCommand::Type::SetHold,
                                    static_cast<uint8_t>(view.hold_enabled ? 1u : 0u)});
                            }
                            ui_dirty = true;
                        } else if (btn_idx >= static_cast<uint8_t>(PanelButton::EncDrumsPush) &&
                                   btn_idx <= static_cast<uint8_t>(PanelButton::EncAcc3Push)) {
                            const std::size_t g =
                                static_cast<std::size_t>(btn_idx - static_cast<uint8_t>(PanelButton::EncDrumsPush));
                            view.groups[g].muted = !view.groups[g].muted;
                            (void)g_sequencer.post_command(arranger::midi::SequencerCommand{
                                arranger::midi::SequencerCommand::Type::SetGroupMute,
                                static_cast<uint32_t>(g),
                                view.groups[g].muted ? 1u : 0u});
                            ui_dirty = true;
                        }
                    } else if (action == arranger::protocol::ButtonAction::LongHold) {
                        if (btn_idx >= static_cast<uint8_t>(PanelButton::EncDrumsPush) &&
                            btn_idx <= static_cast<uint8_t>(PanelButton::EncAcc3Push)) {
                            const std::size_t g =
                                static_cast<std::size_t>(btn_idx - static_cast<uint8_t>(PanelButton::EncDrumsPush));
                            view.groups[g].soloed = !view.groups[g].soloed;
                            (void)g_sequencer.post_command(arranger::midi::SequencerCommand{
                                arranger::midi::SequencerCommand::Type::SetGroupSolo,
                                static_cast<uint32_t>(g),
                                view.groups[g].soloed ? 1u : 0u});
                            ui_dirty = true;
                        }
                    }
                }
            } else if (ui_frame.type == arranger::protocol::UiMsgType::EncoderDelta) {
                uint8_t enc_idx = 0u;
                int8_t delta = 0;
                if (arranger::protocol::decode_encoder_delta(ui_frame, enc_idx, delta) && delta != 0) {
                    if (enc_idx == static_cast<uint8_t>(arranger::config::PanelEncoder::DataTempoStyle)) {
                        int32_t next_bpm = static_cast<int32_t>(view.bpm) + static_cast<int32_t>(delta);
                        if (next_bpm < 20) next_bpm = 20;
                        if (next_bpm > 300) next_bpm = 300;
                        view.bpm = static_cast<uint16_t>(next_bpm);
                        (void)g_sequencer.post_command(arranger::midi::SequencerCommand{
                            arranger::midi::SequencerCommand::Type::SetBpm,
                            static_cast<uint32_t>(view.bpm) * 100u,
                            0u});
                        ui_dirty = true;
                    } else if (enc_idx >= 1u && enc_idx <= arranger::storage::kTrackGroupCount) {
                        const std::size_t g = static_cast<std::size_t>(enc_idx - 1u);
                        int32_t next_lvl =
                            static_cast<int32_t>(view.groups[g].level_pct) + static_cast<int32_t>(delta) * 4;
                        if (next_lvl < 0) next_lvl = 0;
                        if (next_lvl > 127) next_lvl = 127;
                        view.groups[g].level_pct = static_cast<uint8_t>(next_lvl);
                        (void)g_sequencer.post_command(arranger::midi::SequencerCommand{
                            arranger::midi::SequencerCommand::Type::SetGroupLevel,
                            static_cast<uint32_t>(g),
                            static_cast<uint32_t>(view.groups[g].level_pct)});
                        ui_dirty = true;
                    }
                }
            }
        }

        const uint32_t packed_chord = g_live_chord_packed.load(std::memory_order_acquire);
        if (packed_chord != last_chord_packed) {
            last_chord_packed = packed_chord;
            view.current_chord = unpack_chord(packed_chord);
            ui_dirty = true;
        }

        push_panel_leds();

        // Rate-limited OLED refresh (~30 Hz max, only when dirty)
        const uint64_t now_us = time_us_64();
        if (ui_dirty && now_us >= next_oled_refresh_us) {
            renderer.render(framebuffer, view);
            oled.flush(framebuffer);
            ui_dirty = false;
            next_oled_refresh_us = now_us + 33'000u;
        }

        tight_loop_contents();
    }
#endif
}

} // namespace

int main() {
    stdio_init_all();

    // Initialize Core 0 real-time MIDI peripherals, split router, and sequencer before launching Core 1.
    const arranger::storage::SystemConfig default_cfg{};
    g_midi_out.init();
    g_midi_in.init();
    g_split_router.init(
        default_cfg.chord_input_channel,
        default_cfg.chord_split_note,
        default_cfg.midi_soft_thru,
        true,
        default_cfg.chord_easy_mode
            ? arranger::arranger::ChordRecognitionMode::Easy
            : arranger::arranger::ChordRecognitionMode::Fingered);
    g_sequencer.init(g_midi_out, 480u, 120.0);

    // Register Core 0 as lockout victim so Core 1 can safely erase/program Flash.
    multicore_lockout_victim_init();
    multicore_launch_core1(core1_entry);

    // Core 0: Real-time MIDI playback, StyleDrive split routing & UART0 I/O loop (zero-allocation).
    arranger::midi::InboundMidiMessage in_msg{};
    RouterCommand rcmd{};
    while (true) {
        while (g_router_cmds.pop(rcmd)) {
            switch (rcmd.type) {
                case RouterCommand::Type::SetHold:
                    g_split_router.set_hold_enabled(rcmd.value != 0u);
                    break;
                case RouterCommand::Type::SetSyncStart:
                    g_split_router.set_sync_start_armed(rcmd.value != 0u);
                    g_sync_start_armed.store(g_split_router.sync_start_armed(), std::memory_order_release);
                    break;
                case RouterCommand::Type::SetSplitNote:
                    g_split_router.set_split_note(rcmd.value);
                    break;
                case RouterCommand::Type::SetChordChannel:
                    g_split_router.set_chord_channel(rcmd.value);
                    break;
                case RouterCommand::Type::SetEasyMode:
                    g_split_router.set_mode(
                        (rcmd.value != 0u)
                            ? arranger::arranger::ChordRecognitionMode::Easy
                            : arranger::arranger::ChordRecognitionMode::Fingered);
                    break;
            }
        }

        while (g_midi_in.poll_message(in_msg)) {
#if defined(ARRANGER_HW_BRINGUP) && ARRANGER_HW_BRINGUP
            (void)g_bringup_midi_in_log.push(in_msg);
#else
            const auto route_res = g_split_router.route(in_msg);
            if (route_res.forward_thru) {
                (void)g_midi_out.send_message(in_msg.status, in_msg.data1, in_msg.data2, in_msg.length);
            }
            if (route_res.chord_changed) {
                g_sequencer.set_chord(g_split_router.current_chord());
                g_live_chord_packed.store(pack_chord(g_split_router.current_chord()), std::memory_order_release);
            }
            if (route_res.trigger_sync_start) {
                (void)g_sequencer.post_command(
                    arranger::midi::SequencerCommand{arranger::midi::SequencerCommand::Type::Play, 0u, 0u});
                g_sync_start_armed.store(false, std::memory_order_release);
            }
#endif
        }

        g_sequencer.step(time_us_64());
        g_playing_state.store(g_sequencer.is_playing(), std::memory_order_release);
    }
}
