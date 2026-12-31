#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "pico/time.h"
#include "config/BoardConfig.hpp"
#include "display/OledFramebuffer.hpp"
#include "display/Ssd1309Driver.hpp"
#include "midi/LockFreeRingBuffer.hpp"
#include "midi/MidiSequencerEngine.hpp"
#include "midi/UartMidiIn.hpp"
#include "midi/UartMidiOut.hpp"
#include "storage/SdStyleImporter.hpp"
#include "ui_link/UiLinkHost.hpp"

#if defined(ARRANGER_HW_BRINGUP) && ARRANGER_HW_BRINGUP
#include "diagnostics/HardwareBringup.hpp"
#endif

namespace {

arranger::midi::UartMidiOut g_midi_out{};
arranger::midi::UartMidiIn g_midi_in{};
arranger::midi::MidiSequencerEngine g_sequencer{};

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

    bool transport_playing = false;
    uint8_t led_mask = 0u;
    arranger::protocol::UiFrame ui_frame{};

    while (true) {
        while (ui_link.poll_frame(ui_frame)) {
            if (ui_frame.type == arranger::protocol::UiMsgType::ButtonEvent) {
                uint8_t btn_idx = 0u;
                arranger::protocol::ButtonAction action = arranger::protocol::ButtonAction::Pressed;
                bool shift_held = false;
                if (arranger::protocol::decode_button_event(ui_frame, btn_idx, action, shift_held) &&
                    action == arranger::protocol::ButtonAction::Pressed) {
                    if (btn_idx == static_cast<uint8_t>(arranger::config::PanelButton::StartStop)) {
                        transport_playing = !transport_playing;
                        arranger::midi::SequencerCommand cmd{};
                        cmd.type = transport_playing
                                       ? arranger::midi::SequencerCommand::Type::Play
                                       : arranger::midi::SequencerCommand::Type::Stop;
                        (void)g_sequencer.post_command(cmd);

                        const uint8_t start_led =
                            static_cast<uint8_t>(1u << static_cast<uint8_t>(arranger::config::PanelLed::StartStop));
                        led_mask = transport_playing
                                       ? static_cast<uint8_t>(led_mask | start_led)
                                       : static_cast<uint8_t>(led_mask & static_cast<uint8_t>(~start_led));
                        ui_link.send_led_mask(led_mask, 0u);
                    }
                }
            }
        }
        tight_loop_contents();
    }
#endif
}

} // namespace

int main() {
    stdio_init_all();

    // Initialize Core 0 real-time MIDI peripherals and sequencer before launching Core 1.
    g_midi_out.init();
    g_midi_in.init();
    g_sequencer.init(g_midi_out, 480u, 120.0);

    // Register Core 0 as lockout victim so Core 1 can safely erase/program Flash.
    multicore_lockout_victim_init();
    multicore_launch_core1(core1_entry);

    // Core 0: Real-time MIDI playback & UART0 I/O loop (strictly zero-allocation).
    arranger::midi::InboundMidiMessage in_msg{};
    while (true) {
        while (g_midi_in.poll_message(in_msg)) {
#if defined(ARRANGER_HW_BRINGUP) && ARRANGER_HW_BRINGUP
            (void)g_bringup_midi_in_log.push(in_msg);
#else
            if (g_midi_in.soft_thru_enabled()) {
                (void)g_midi_out.send_message(in_msg.status, in_msg.data1, in_msg.data2, in_msg.length);
            }
#endif
        }
        g_sequencer.step(time_us_64());
    }
}
