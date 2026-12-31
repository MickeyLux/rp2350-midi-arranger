#include <cstdint>
#include "pico/stdlib.h"
#include "pico/time.h"
#include "config/BoardConfig.hpp"
#include "protocol/UiProtocol.hpp"
#include "input/ShiftRegisterBus.hpp"
#include "input/EncoderBank.hpp"
#include "input/FootswitchHandler.hpp"
#include "input/PanelButtonHandler.hpp"
#include "ui_link/UiLinkClient.hpp"

namespace {

constexpr uint16_t kLedBlinkHalfPeriodMs = 250u;   // 2 Hz blink rate
constexpr uint16_t kHeartbeatIntervalMs = 1'000u;  // 1 Hz liveness + switch snapshot

uint8_t compute_effective_led_mask(uint8_t steady_mask, uint8_t blink_mask, bool blink_on) noexcept {
    const uint8_t steady_only = static_cast<uint8_t>(steady_mask & static_cast<uint8_t>(~blink_mask));
    const uint8_t blink_part = blink_on ? blink_mask : 0u;
    return static_cast<uint8_t>(steady_only | blink_part);
}

} // namespace

int main() {
    using Ui = arranger::config::BoardConfig::UiBoard;

    stdio_init_all();

    arranger::ui::ShiftRegisterBus shift_bus;
    arranger::ui::EncoderBank encoders;
    arranger::ui::PanelButtonHandler panel_buttons;
    arranger::ui::FootswitchHandler footswitches;
    arranger::ui::UiLinkClient ui_link;

    shift_bus.init();
    encoders.init();
    panel_buttons.init();
    footswitches.init();
    ui_link.init();

    uint8_t led_steady_mask = 0u;
    uint8_t led_blink_mask = 0u;
    uint16_t blink_tick_ms = 0u;
    bool blink_on = false;

    uint16_t heartbeat_tick_ms = 0u;
    uint8_t heartbeat_seq = 0u;

    absolute_time_t next_scan_time = make_timeout_time_us(Ui::kScanIntervalUs);

    // Deterministic 1 kHz UI scan loop (2x 74HC165N, 1x 74HC595N, 6x PEC11R, FS1-FS4)
    while (true) {
        // 1. Drain incoming commands from RP2350 Mainboard (SetLeds, RequestSync)
        arranger::protocol::UiFrame rx_frame{};
        while (ui_link.poll_frame(rx_frame)) {
            if (rx_frame.type == arranger::protocol::UiMsgType::SetLeds) {
                uint8_t new_steady = 0u;
                uint8_t new_blink = 0u;
                if (arranger::protocol::decode_set_leds(rx_frame, new_steady, new_blink)) {
                    led_steady_mask = new_steady;
                    led_blink_mask = new_blink;
                }
            } else if (rx_frame.type == arranger::protocol::UiMsgType::RequestSync) {
                ui_link.send_heartbeat(
                    heartbeat_seq++,
                    panel_buttons.stable_mask(),
                    footswitches.stable_mask());
                heartbeat_tick_ms = 0u;
            }
        }

        // 2. Update 2 Hz blink phase and drive 74HC595N + read 2x 74HC165N via SPI0
        ++blink_tick_ms;
        if (blink_tick_ms >= kLedBlinkHalfPeriodMs) {
            blink_tick_ms = 0u;
            blink_on = !blink_on;
        }
        const uint8_t effective_leds =
            compute_effective_led_mask(led_steady_mask, led_blink_mask, blink_on);
        const uint16_t raw_buttons = shift_bus.transfer(effective_leds);
        panel_buttons.poll_1ms(raw_buttons);

        // 3. Sample 6x PEC11R quadrature encoders and 4x direct footswitches
        encoders.sample();
        footswitches.poll_1ms();

        // 4. Transmit debounced panel button events (press / release / 600 ms hold + shift)
        arranger::ui::PanelButtonEvent btn_ev{};
        while (panel_buttons.pop_event(btn_ev)) {
            ui_link.send_button_event(btn_ev.button_index, btn_ev.action, btn_ev.shift_held);
        }

        // 5. Transmit non-zero encoder detent deltas
        for (std::size_t i = 0; i < arranger::ui::EncoderBank::kCount; ++i) {
            const int8_t delta = encoders.consume_delta(i);
            if (delta != 0) {
                ui_link.send_encoder_delta(static_cast<uint8_t>(i), delta);
            }
        }

        // 6. Transmit single / paired chord / long-hold footswitch events
        uint8_t fs_mask = 0u;
        bool fs_long_hold = false;
        while (footswitches.pop_event(fs_mask, fs_long_hold)) {
            ui_link.send_footswitch_event(fs_mask, fs_long_hold);
        }

        // 7. Periodic 1 Hz heartbeat & switch-state snapshot
        ++heartbeat_tick_ms;
        if (heartbeat_tick_ms >= kHeartbeatIntervalMs) {
            heartbeat_tick_ms = 0u;
            ui_link.send_heartbeat(
                heartbeat_seq++,
                panel_buttons.stable_mask(),
                footswitches.stable_mask());
        }

        // 8. Pace loop to exact 1 kHz cadence without drift
        sleep_until(next_scan_time);
        next_scan_time = delayed_by_us(next_scan_time, Ui::kScanIntervalUs);
        if (absolute_time_diff_us(get_absolute_time(), next_scan_time) < 0) {
            next_scan_time = make_timeout_time_us(Ui::kScanIntervalUs);
        }
    }
}
