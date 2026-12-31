#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "config/BoardConfig.hpp"
#include "midi/MidiSequencerEngine.hpp"
#include "ui_link/UiLinkHost.hpp"

namespace {

void core1_entry() {
    // Core 1 handles Arranger UI state, SSD1309 OLED rendering,
    // Micro-SD import/export (with multicore lockout), and UART1 UI link.
    arranger::ui_link::UiLinkHost ui_link;
    ui_link.init();
    ui_link.request_sync();

    arranger::protocol::UiFrame ui_frame{};
    while (true) {
        while (ui_link.poll_frame(ui_frame)) {
            // Dispatched to ArrangerController in Next 3
            (void)ui_frame;
        }
        tight_loop_contents();
    }
}

} // namespace

int main() {
    stdio_init_all();

    // Register Core 0 as lockout victim so Core 1 can safely erase/program Flash
    multicore_lockout_victim_init();
    multicore_launch_core1(core1_entry);

    // Core 0: Real-time MIDI playback & UART0 I/O loop
    while (true) {
        tight_loop_contents();
    }
}
