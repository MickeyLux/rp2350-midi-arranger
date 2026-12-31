#pragma once

#include <cstdint>
#include <cstdio>
#include "config/BoardConfig.hpp"
#include "display/OledFramebuffer.hpp"
#include "display/Ssd1309Driver.hpp"
#include "midi/MidiSequencerEngine.hpp"
#include "midi/UartMidiIn.hpp"
#include "midi/UartMidiOut.hpp"
#include "protocol/UiProtocol.hpp"
#include "storage/SdStyleImporter.hpp"
#include "ui_link/UiLinkHost.hpp"

#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
#include "pico/stdlib.h"
#include "pico/time.h"
#endif

namespace arranger::diagnostics {

/**
 * @brief Interactive hardware bring-up suite for breadboard and PCB validation.
 *
 * Activated only when built with -DARRANGER_HW_BRINGUP=ON.
 * Provides:
 * - SSD1309 128x64 orientation & geometry test pattern
 * - SPI1 Micro-SD + FAT32 mount & root directory listing
 * - Live RP2040 <-> RP2350 UART link event monitor + LED echo
 * - MIDI OUT test note trigger & MIDI IN loopback monitor
 * - Interactive USB-Serial keys ('m'=SD, 'o'=invert OLED, 's'=sleep OLED, 'n'=MIDI note, 'l'=LED walk, 'r'=sync)
 */
class HardwareBringup {
public:
    static void draw_oled_test_pattern(display::OledFramebuffer& fb) noexcept {
        fb.clear(false);

        // Outer and inset frames to verify full 128x64 active area & zero column offset.
        fb.draw_rect(0u, 0u, 128u, 64u, true);
        fb.draw_rect(2u, 2u, 124u, 60u, true);

        // Top-left 8x8 solid marker verifies non-flipped orientation (SEG remap / COM scan).
        fb.fill_rect(6u, 6u, 8u, 8u, true);

        // Header divider line
        fb.draw_hline(4u, 17u, 120u, true);

        // Five vertical bar meters representing the 5 track encoder groups (Drums..Acc3).
        const uint8_t heights[5] = {30u, 24u, 18u, 26u, 20u};
        for (uint8_t i = 0u; i < 5u; ++i) {
            const uint8_t x = static_cast<uint8_t>(14u + i * 22u);
            const uint8_t h = heights[i];
            const uint8_t y = static_cast<uint8_t>(52u - h);
            fb.draw_rect(x, 22u, 14u, 30u, true);
            fb.fill_rect(static_cast<uint8_t>(x + 2u), y, 10u, h, true);
        }

        // Bottom 1-pixel checkerboard strip to verify crisp pixel addressing.
        for (uint8_t x = 6u; x < 122u; x = static_cast<uint8_t>(x + 2u)) {
            fb.set_pixel(x, 56u, true);
            fb.set_pixel(static_cast<uint8_t>(x + 1u), 57u, true);
            fb.set_pixel(x, 58u, true);
        }
    }

#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
    static const char* card_type_name(storage::SdCardType type) noexcept {
        switch (type) {
            case storage::SdCardType::SdV1: return "SD v1 (SDSC)";
            case storage::SdCardType::SdV2Byte: return "SD v2 (SDSC byte-addr)";
            case storage::SdCardType::SdV2Block: return "SDHC/SDXC (block-addr)";
            case storage::SdCardType::None:
            default: return "None";
        }
    }

    static const char* button_action_name(protocol::ButtonAction action) noexcept {
        switch (action) {
            case protocol::ButtonAction::Pressed: return "PRESSED";
            case protocol::ButtonAction::Released: return "RELEASED";
            case protocol::ButtonAction::LongHold: return "LONG_HOLD";
            default: return "UNKNOWN";
        }
    }

    static void print_sd_report(storage::SdStyleImporter& importer) noexcept {
        std::printf("\n[SD] Card Detect (GP%u): %s\n",
                    static_cast<unsigned>(config::BoardConfig::Mainboard::kSdCdPin),
                    importer.is_card_present() ? "PRESENT" : "NO CARD");
        if (!importer.is_card_present()) {
            return;
        }

        importer.unmount();
        const bool ok = importer.mount();
        const auto& sd = importer.sd_card();
        std::printf("[SD] CardType=%s, SPI1=%lu Hz, FAT32=%s\n",
                    card_type_name(sd.card_type()),
                    static_cast<unsigned long>(sd.current_baud_hz()),
                    ok ? "MOUNTED" : "FAILED");

        if (!ok) {
            return;
        }

        std::printf("[SD] Root directory listing (max 16 entries):\n");
        std::size_t count = 0u;
        (void)importer.volume().list_root([&](const storage::Fat32DirEntry& e) noexcept -> bool {
            if (e.is_directory) {
                std::printf("  <DIR>  %s\n", e.name);
            } else {
                std::printf("  %7lu  %s\n", static_cast<unsigned long>(e.file_size), e.name);
            }
            ++count;
            return count < 16u;
        });
        if (count == 0u) {
            std::printf("  (empty)\n");
        }
    }

    static void run_core1_bringup(
        display::OledFramebuffer& fb,
        display::Ssd1309Driver& oled,
        storage::SdStyleImporter& sd_importer,
        ui_link::UiLinkHost& ui_link,
        midi::UartMidiOut& midi_out,
        midi::LockFreeRingBuffer<midi::InboundMidiMessage, 32>& midi_in_log) noexcept {
        draw_oled_test_pattern(fb);
        oled.flush(fb);

        // Give host USB-CDC terminal a moment to attach after reset.
        sleep_ms(1200u);
        std::printf("\n==============================================\n");
        std::printf(" RP2350 MIDI Arranger — HARDWARE BRING-UP MODE\n");
        std::printf("==============================================\n");
        std::printf("Keys: [m] SD/FAT32 check  [o] OLED invert  [s] OLED sleep\n");
        std::printf("      [n] MIDI test note  [l] LED walk     [r] RequestSync\n");

        print_sd_report(sd_importer);

        uint8_t led_steady = 0u;
        uint8_t led_blink = 0u;
        uint8_t led_walk_step = 0u;
        bool oled_inverted = false;
        bool oled_on = true;
        bool note_pending_off = false;
        uint64_t note_off_at_us = 0u;

        auto trigger_test_note = [&]() noexcept {
            (void)midi_out.send_message(0x90u, 60u, 100u, 3u);
            note_pending_off = true;
            note_off_at_us = time_us_64() + 250'000u;
            std::printf("[MIDI OUT] Test Note On Ch1 C4 (60) vel=100\n");
        };

        protocol::UiFrame ui_frame{};
        midi::InboundMidiMessage in_msg{};

        while (true) {
            // 1. Complete pending test Note Off after 250 ms
            if (note_pending_off && time_us_64() >= note_off_at_us) {
                (void)midi_out.send_message(0x80u, 60u, 0u, 3u);
                note_pending_off = false;
                std::printf("[MIDI OUT] Test Note Off Ch1 C4 (60)\n");
            }

            // 2. Log inbound MIDI messages received by Core 0 (e.g. DIN-5 loopback)
            while (midi_in_log.pop(in_msg)) {
                std::printf("[MIDI IN] status=0x%02X d1=%u d2=%u (len=%u)\n",
                            static_cast<unsigned>(in_msg.status),
                            static_cast<unsigned>(in_msg.data1),
                            static_cast<unsigned>(in_msg.data2),
                            static_cast<unsigned>(in_msg.length));
            }

            // 3. Log RP2040 UI frames and echo LEDs back over UART1
            while (ui_link.poll_frame(ui_frame)) {
                switch (ui_frame.type) {
                    case protocol::UiMsgType::ButtonEvent: {
                        uint8_t idx = 0u;
                        protocol::ButtonAction act = protocol::ButtonAction::Pressed;
                        bool shift = false;
                        if (protocol::decode_button_event(ui_frame, idx, act, shift)) {
                            std::printf("[UI] BTN %2u %-9s%s\n",
                                        static_cast<unsigned>(idx),
                                        button_action_name(act),
                                        shift ? " +SHIFT" : "");
                            if (idx < 8u && act == protocol::ButtonAction::Pressed) {
                                led_steady = static_cast<uint8_t>(led_steady ^ static_cast<uint8_t>(1u << idx));
                                ui_link.send_led_mask(led_steady, led_blink);
                                if (idx == static_cast<uint8_t>(config::PanelButton::StartStop)) {
                                    trigger_test_note();
                                }
                            } else if (idx < 8u && act == protocol::ButtonAction::LongHold) {
                                led_blink = static_cast<uint8_t>(led_blink ^ static_cast<uint8_t>(1u << idx));
                                ui_link.send_led_mask(led_steady, led_blink);
                            }
                        }
                        break;
                    }
                    case protocol::UiMsgType::EncoderDelta: {
                        uint8_t idx = 0u;
                        int8_t delta = 0;
                        if (protocol::decode_encoder_delta(ui_frame, idx, delta)) {
                            std::printf("[UI] ENC %u delta=%+d\n",
                                        static_cast<unsigned>(idx),
                                        static_cast<int>(delta));
                        }
                        break;
                    }
                    case protocol::UiMsgType::FootswitchEvent: {
                        uint8_t mask = 0u;
                        bool hold = false;
                        if (protocol::decode_footswitch_event(ui_frame, mask, hold)) {
                            std::printf("[UI] FS mask=0x%X %s\n",
                                        static_cast<unsigned>(mask),
                                        hold ? "LONG_HOLD" : "TAP");
                            led_steady = static_cast<uint8_t>(led_steady ^ mask);
                            ui_link.send_led_mask(led_steady, led_blink);
                            if ((mask & 0x01u) != 0u) {
                                trigger_test_note();
                            }
                        }
                        break;
                    }
                    case protocol::UiMsgType::Heartbeat: {
                        uint8_t seq = 0u;
                        uint16_t btns = 0u;
                        uint8_t fs = 0u;
                        if (protocol::decode_heartbeat(ui_frame, seq, btns, fs)) {
                            std::printf("[UI] HB seq=%3u btns=0x%04X fs=0x%X (crc_err=%lu frame_err=%lu)\n",
                                        static_cast<unsigned>(seq),
                                        static_cast<unsigned>(btns),
                                        static_cast<unsigned>(fs),
                                        static_cast<unsigned long>(ui_link.crc_errors()),
                                        static_cast<unsigned long>(ui_link.framing_errors()));
                        }
                        break;
                    }
                    default:
                        break;
                }
            }

            // 4. Interactive USB-Serial keys
            const int ch = getchar_timeout_us(0u);
            if (ch != PICO_ERROR_TIMEOUT) {
                switch (ch) {
                    case 'm':
                    case 'M':
                        print_sd_report(sd_importer);
                        break;
                    case 'o':
                    case 'O':
                        oled_inverted = !oled_inverted;
                        oled.set_inverted(oled_inverted);
                        std::printf("[OLED] Inverted=%s\n", oled_inverted ? "ON" : "OFF");
                        break;
                    case 's':
                    case 'S':
                        oled_on = !oled_on;
                        oled.set_display_on(oled_on);
                        std::printf("[OLED] Display=%s\n", oled_on ? "ON" : "SLEEP");
                        break;
                    case 'n':
                    case 'N':
                        trigger_test_note();
                        break;
                    case 'l':
                    case 'L': {
                        const uint8_t mask = (led_walk_step < 8u)
                                                 ? static_cast<uint8_t>(1u << led_walk_step)
                                                 : ((led_walk_step == 8u) ? 0xFFu : 0x00u);
                        led_walk_step = static_cast<uint8_t>((led_walk_step + 1u) % 10u);
                        led_steady = mask;
                        led_blink = 0u;
                        ui_link.send_led_mask(led_steady, led_blink);
                        std::printf("[UI] Sent SetLeds steady=0x%02X blink=0x00\n",
                                    static_cast<unsigned>(led_steady));
                        break;
                    }
                    case 'r':
                    case 'R':
                        ui_link.request_sync();
                        std::printf("[UI] Sent RequestSync\n");
                        break;
                    default:
                        break;
                }
            }

            tight_loop_contents();
        }
    }
#endif
};

} // namespace arranger::diagnostics
