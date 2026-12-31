#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "config/BoardConfig.hpp"
#include "display/OledFramebuffer.hpp"
#include "display/Ssd1309Driver.hpp"
#include "midi/MidiSequencerEngine.hpp"
#include "storage/SdStyleImporter.hpp"
#include "ui_link/UiLinkHost.hpp"

namespace {

void core1_entry() {
    // Core 1 handles Arranger UI state, SSD1309 OLED rendering,
    // Micro-SD import/export (with multicore lockout), and UART1 UI link.
    arranger::display::OledFramebuffer framebuffer;
    arranger::display::Ssd1309Driver oled;
    arranger::storage::SdStyleImporter sd_importer;
    arranger::ui_link::UiLinkHost ui_link;

    framebuffer.clear(false);
    oled.init();
    oled.flush(framebuffer);

    sd_importer.init();
    if (sd_importer.is_card_present()) {
        (void)sd_importer.mount();
    }

    ui_link.init();
    ui_link.request_sync();

    arranger::protocol::UiFrame ui_frame{};
    while (true) {
        while (ui_link.poll_frame(ui_frame)) {
            // Dispatched to ArrangerController in upcoming milestone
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
