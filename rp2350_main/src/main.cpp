#include <atomic>
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "pico/time.h"
#include "arranger/MidiSplitRouter.hpp"
#include "config/BoardConfig.hpp"
#include "display/OledFramebuffer.hpp"
#include "display/Ssd1309Driver.hpp"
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

arranger::midi::UartMidiOut g_midi_out{};
arranger::midi::UartMidiIn g_midi_in{};
arranger::arranger::MidiSplitRouter g_split_router{};
arranger::midi::MidiSequencerEngine g_sequencer{};
arranger::midi::LockFreeRingBuffer<RouterCommand, 32> g_router_cmds{};

std::atomic<bool> g_playing_state{false};
std::atomic<bool> g_sync_start_armed{false};

#if defined(ARRANGER_HW_BRINGUP) && ARRANGER_HW_BRINGUP
arranger::midi::LockFreeRingBuffer<arranger::midi::InboundMidiMessage, 32> g_bringup_midi_in_log{};
#endif

void core1_entry() {
    // Core 1 handles Arranger UI state, SSD1309 OLED rendering,
    // Micro-SD FAT32 import/export (with multicore lockout), and UART1 UI link.
    arranger::display::OledFramebuffer framebuffer;
    arranger::display::Ssd1309Driver oled;
    arranger::storage::SdStyleImporter sd_importer;
    arranger::ui_link::UiLinkHost ui_link;

    framebuffer.clear(false);
    oled.init();
    oled.flush(framebuffer);

    sd_importer.init();
    ui_link.init();
    ui_link.request_sync();

#if defined(ARRANGER_HW_BRINGUP) && ARRANGER_HW_BRINGUP
    arranger::diagnostics::HardwareBringup::run_core1_bringup(
        framebuffer, oled, sd_importer, ui_link, g_midi_out, g_bringup_midi_in_log);
#else
    if (sd_importer.is_card_present()) {
        (void)sd_importer.mount();
    }

    bool hold_enabled = true;
    uint8_t last_steady_leds = 0xFFu;
    uint8_t last_blink_leds = 0xFFu;
    arranger::protocol::UiFrame ui_frame{};

    auto push_panel_leds = [&]() noexcept {
        using arranger::config::PanelLed;
        const bool playing = g_playing_state.load(std::memory_order_acquire);
        const bool sync_armed = g_sync_start_armed.load(std::memory_order_acquire);

        uint8_t steady = 0u;
        uint8_t blink = 0u;
        if (playing) {
            steady = static_cast<uint8_t>(steady | static_cast<uint8_t>(1u << static_cast<uint8_t>(PanelLed::StartStop)));
        }
        if (sync_armed) {
            blink = static_cast<uint8_t>(blink | static_cast<uint8_t>(1u << static_cast<uint8_t>(PanelLed::SyncStart)));
        }
        if (hold_enabled) {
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
                if (arranger::protocol::decode_button_event(ui_frame, btn_idx, action, shift_held) &&
                    action == arranger::protocol::ButtonAction::Pressed) {
                    using arranger::config::PanelButton;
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
                    } else if (btn_idx == static_cast<uint8_t>(PanelButton::SyncStart)) {
                        const bool next_armed = !g_sync_start_armed.load(std::memory_order_acquire);
                        (void)g_router_cmds.push(RouterCommand{
                            RouterCommand::Type::SetSyncStart,
                            static_cast<uint8_t>(next_armed ? 1u : 0u)});
                    } else if (btn_idx == static_cast<uint8_t>(PanelButton::Hold)) {
                        hold_enabled = !hold_enabled;
                        (void)g_router_cmds.push(RouterCommand{
                            RouterCommand::Type::SetHold,
                            static_cast<uint8_t>(hold_enabled ? 1u : 0u)});
                    }
                }
            }
        }
        push_panel_leds();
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
