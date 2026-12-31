#include "pico/stdlib.h"
#include "config/BoardConfig.hpp"
#include "input/ShiftRegisterBus.hpp"
#include "input/EncoderBank.hpp"
#include "input/FootswitchHandler.hpp"
#include "ui_link/UiLinkClient.hpp"

int main() {
    stdio_init_all();

    // 1 kHz UI scan loop for 2x 74HC165N, 1x 74HC595N, 6x PEC11R, and FS1-FS4
    while (true) {
        tight_loop_contents();
    }
}
