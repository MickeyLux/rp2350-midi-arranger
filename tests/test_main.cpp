#include <cstdio>
#include <cstdlib>
#include "config/BoardConfig.hpp"
#include "protocol/UiProtocol.hpp"
#include "midi/TempoAccumulator.hpp"
#include "midi/DeliveryHeap.hpp"
#include "midi/LockFreeRingBuffer.hpp"
#include "midi/ActiveNoteTracker.hpp"
#include "arranger/NoteTransposer.hpp"
#include "storage/Crc32.hpp"
#include "storage/SmfWriter.hpp"
#include "storage/SdCardSpi.hpp"
#include "storage/SdStyleImporter.hpp"
#include "display/OledFramebuffer.hpp"
#include "display/Ssd1309Driver.hpp"
#include "input/ShiftRegisterBus.hpp"
#include "input/EncoderBank.hpp"
#include "input/FootswitchHandler.hpp"
#include "input/PanelButtonHandler.hpp"
#include "ui_link/UiLinkClient.hpp"
#include "ui_link/UiLinkHost.hpp"

#define CHECK(expr)                                                                 \
    do {                                                                            \
        if (!(expr)) {                                                              \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", #expr, __FILE__, __LINE__); \
            return 1;                                                               \
        }                                                                           \
    } while (0)

namespace {

int test_tempo_accumulator() {
    arranger::midi::TempoAccumulator tempo;
    tempo.configure(480u, 120.0);

    uint64_t total_us = 0;
    uint32_t clock_pulses = 0;
    for (uint32_t i = 0; i < 480u; ++i) {
        bool emit_clock = false;
        total_us += tempo.advance_tick(emit_clock);
        if (emit_clock) {
            ++clock_pulses;
        }
    }
    // 1 quarter note at 120 BPM = exactly 500,000 us and 24 MIDI clock pulses
    CHECK(total_us == 500'000ULL);
    CHECK(clock_pulses == 24u);
    return 0;
}

int test_delivery_heap_and_ring_buffer() {
    arranger::midi::DeliveryHeap<8> heap;
    CHECK(heap.push({300u, 0x90u, 60u, 100u, 3u}));
    CHECK(heap.push({100u, 0x90u, 64u, 100u, 3u}));
    CHECK(heap.push({200u, 0x90u, 67u, 100u, 3u}));

    CHECK(heap.pop().fire_at_us == 100u);
    CHECK(heap.pop().fire_at_us == 200u);
    CHECK(heap.pop().fire_at_us == 300u);
    CHECK(heap.empty());

    arranger::midi::LockFreeRingBuffer<uint32_t, 4> rb;
    CHECK(rb.push(10u));
    CHECK(rb.push(20u));
    uint32_t v = 0;
    CHECK(rb.pop(v) && v == 10u);
    CHECK(rb.pop(v) && v == 20u);
    CHECK(rb.empty());
    return 0;
}

int test_note_transposer_and_vlq() {
    arranger::storage::CasmTrackRule rule{};
    rule.source_root = 0; // C
    rule.note_low = 36;
    rule.note_high = 60;
    rule.ntr = arranger::storage::NoteTranspositionRule::RootTrans;
    rule.ntt = arranger::storage::NoteTranspositionTable::Chord;

    arranger::arranger::Chord g_major{};
    g_major.root = 7; // G
    g_major.bass = 7;
    g_major.valid = true;

    // C3 (48) transposed from C to G -> G3 (55)
    CHECK(arranger::arranger::NoteTransposer::transpose_note(48u, rule, g_major) == 55u);

    uint8_t vlq[4]{};
    const std::size_t n = arranger::storage::SmfWriter::encode_vlq(500u, vlq);
    CHECK(n == 2u);
    CHECK(vlq[0] == 0x83u && vlq[1] == 0x74u);
    return 0;
}

int test_crc_helpers() {
    const uint8_t sample[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    CHECK(arranger::storage::compute_crc32(sample, sizeof(sample)) == 0xCBF4'3926u);
    CHECK(arranger::protocol::compute_crc8(sample, sizeof(sample)) == 0xF4u);
    return 0;
}

int test_shift_register_bus() {
    using arranger::config::PanelButton;
    using arranger::ui::ShiftRegisterBus;

    // 1. Verify 2-byte TX encoding (tx[0] flushed, tx[1] holds LED mask)
    const auto tx = ShiftRegisterBus::encode_tx_bytes(0xA5u);
    CHECK(tx[0] == 0x00u);
    CHECK(tx[1] == 0xA5u);

    // 2. Verify active-LOW RX decoding across both 74HC165N chips
    CHECK(ShiftRegisterBus::decode_rx_bytes(0xFFu, 0xFFu) == 0x0000u);

    const uint16_t sync_start_bit =
        static_cast<uint16_t>(1u << static_cast<uint8_t>(PanelButton::SyncStart));
    const uint16_t shift_menu_bit =
        static_cast<uint16_t>(1u << static_cast<uint8_t>(PanelButton::ShiftMenu));
    const uint16_t back_bit =
        static_cast<uint16_t>(1u << static_cast<uint8_t>(PanelButton::Back));
    const uint16_t enc_acc3_bit =
        static_cast<uint16_t>(1u << static_cast<uint8_t>(PanelButton::EncAcc3Push));

    CHECK(ShiftRegisterBus::decode_rx_bytes(0xFFu, 0xFEu) == sync_start_bit);
    CHECK(ShiftRegisterBus::decode_rx_bytes(0xFFu, 0x7Fu) == shift_menu_bit);
    CHECK(ShiftRegisterBus::decode_rx_bytes(0xFEu, 0xFFu) == back_bit);
    CHECK(ShiftRegisterBus::decode_rx_bytes(0x7Fu, 0xFFu) == enc_acc3_bit);

    // Multiple buttons across U_SR1 (StartStop = bit 1) and U_SR2 (EditMenu = bit 9, EncDataPush = bit 10)
    const uint16_t expected_combo = static_cast<uint16_t>(
        (1u << static_cast<uint8_t>(PanelButton::StartStop)) |
        (1u << static_cast<uint8_t>(PanelButton::EditMenu)) |
        (1u << static_cast<uint8_t>(PanelButton::EncDataPush)));
    const uint8_t rx0_sr2 = static_cast<uint8_t>(~0x06u); // bits 1 and 2 of U_SR2 (global bits 9, 10)
    const uint8_t rx1_sr1 = static_cast<uint8_t>(~0x02u); // bit 1 of U_SR1 (global bit 1)
    CHECK(ShiftRegisterBus::decode_rx_bytes(rx0_sr2, rx1_sr1) == expected_combo);

    // 3. Verify host-mocked transfer() round-trip
    ShiftRegisterBus bus;
    bus.init();
    CHECK(bus.last_led_mask() == 0x00u);
    CHECK(bus.transfer(0x00u) == 0x0000u);

    bus.set_mock_rx_bytes(rx0_sr2, rx1_sr1);
    const uint16_t pressed = bus.transfer(0x3Cu);
    CHECK(pressed == expected_combo);
    CHECK(bus.last_led_mask() == 0x3Cu);
    CHECK(bus.last_tx_bytes()[0] == 0x00u);
    CHECK(bus.last_tx_bytes()[1] == 0x3Cu);
    return 0;
}

int test_encoder_bank() {
    using arranger::ui::EncoderBank;

    EncoderBank bank;
    bank.init();
    for (std::size_t i = 0; i < EncoderBank::kCount; ++i) {
        CHECK(bank.peek_delta(i) == 0);
        CHECK(bank.consume_delta(i) == 0);
    }

    // Helper lambdas for 1 full PEC11R CW / CCW detent cycle starting at 0b11
    auto step_cw = [&](std::size_t idx) {
        bank.sample_raw(idx, 0b01u);
        bank.sample_raw(idx, 0b00u);
        bank.sample_raw(idx, 0b10u);
        bank.sample_raw(idx, 0b11u);
    };
    auto step_ccw = [&](std::size_t idx) {
        bank.sample_raw(idx, 0b10u);
        bank.sample_raw(idx, 0b00u);
        bank.sample_raw(idx, 0b01u);
        bank.sample_raw(idx, 0b11u);
    };

    // 1. Single CW detent emits +1 only after all 4 quarter-steps
    bank.sample_raw(0u, 0b01u);
    CHECK(bank.peek_delta(0u) == 0);
    bank.sample_raw(0u, 0b00u);
    CHECK(bank.peek_delta(0u) == 0);
    bank.sample_raw(0u, 0b10u);
    CHECK(bank.peek_delta(0u) == 0);
    bank.sample_raw(0u, 0b11u);
    CHECK(bank.peek_delta(0u) == 1);
    CHECK(bank.consume_delta(0u) == 1);
    CHECK(bank.consume_delta(0u) == 0);

    // 2. Single CCW detent emits -1
    step_ccw(0u);
    CHECK(bank.consume_delta(0u) == -1);

    // 3. Contact bounce on transitions cancels out cleanly
    bank.sample_raw(1u, 0b01u);
    bank.sample_raw(1u, 0b11u); // bounce back
    bank.sample_raw(1u, 0b01u);
    bank.sample_raw(1u, 0b00u);
    bank.sample_raw(1u, 0b01u); // bounce back
    bank.sample_raw(1u, 0b00u);
    bank.sample_raw(1u, 0b10u);
    bank.sample_raw(1u, 0b11u);
    CHECK(bank.consume_delta(1u) == 1);

    // 4. Invalid 2-bit jump (11 -> 00) produces no delta
    bank.sample_raw(2u, 0b00u);
    bank.sample_raw(2u, 0b11u);
    CHECK(bank.consume_delta(2u) == 0);

    // 5. Multi-channel sample_all(): Enc0 CW (+2) while Enc5 CCW (-1)
    bank.reset(0b11u);
    const std::array<uint8_t, EncoderBank::kCount> seq[4] = {
        {0b01u, 0b11u, 0b11u, 0b11u, 0b11u, 0b10u},
        {0b00u, 0b11u, 0b11u, 0b11u, 0b11u, 0b00u},
        {0b10u, 0b11u, 0b11u, 0b11u, 0b11u, 0b01u},
        {0b11u, 0b11u, 0b11u, 0b11u, 0b11u, 0b11u},
    };
    for (const auto& frame : seq) {
        bank.sample_all(frame);
    }
    step_cw(0u);
    CHECK(bank.consume_delta(0u) == 2);
    CHECK(bank.consume_delta(5u) == -1);
    CHECK(bank.consume_delta(3u) == 0);

    // 6. Saturation clamping (+127 / -127) and out-of-bounds safety
    for (int i = 0; i < 200; ++i) {
        step_cw(4u);
    }
    CHECK(bank.consume_delta(4u) == EncoderBank::kMaxDelta);

    for (int i = 0; i < 200; ++i) {
        step_ccw(4u);
    }
    CHECK(bank.consume_delta(4u) == EncoderBank::kMinDelta);

    bank.sample_raw(99u, 0b01u);
    CHECK(bank.consume_delta(99u) == 0);
    return 0;
}

int test_footswitch_handler() {
    using arranger::ui::FootswitchHandler;

    FootswitchHandler fs;
    fs.init();

    auto poll_n = [&](uint8_t mask, uint32_t ms) {
        for (uint32_t i = 0; i < ms; ++i) {
            fs.poll_1ms(mask);
        }
    };

    uint8_t mask = 0u;
    bool long_hold = false;

    // 1. Debounce rejects glitches shorter than kDebounceTicks (10 ms)
    poll_n(0b0001u, 9u);
    CHECK(fs.stable_mask() == 0u);
    poll_n(0b0000u, 1u); // glitch resets debounce counter
    poll_n(0b0001u, 9u);
    CHECK(fs.stable_mask() == 0u);
    CHECK(!fs.pop_event(mask, long_hold));

    // 2. Quick single tap (< 60 ms chord window) emits immediately on debounced release
    fs.reset();
    poll_n(0b0001u, 10u); // stabilizes pressed at tick 10
    CHECK(fs.stable_mask() == 0b0001u);
    poll_n(0b0001u, 20u); // held 20 ms
    poll_n(0b0000u, 10u); // stabilizes released
    CHECK(fs.stable_mask() == 0u);
    CHECK(fs.pop_event(mask, long_hold));
    CHECK(mask == 0b0001u);
    CHECK(!long_hold);
    CHECK(!fs.pop_event(mask, long_hold));

    // 3. Normal single press (held 150 ms, between 60 ms and 600 ms) emits short press on release
    fs.reset();
    poll_n(0b0010u, 10u);  // debounced press FS2
    poll_n(0b0010u, 150u); // held 150 ms
    CHECK(!fs.pop_event(mask, long_hold));
    poll_n(0b0000u, 10u);  // debounced release
    CHECK(fs.pop_event(mask, long_hold));
    CHECK(mask == 0b0010u);
    CHECK(!long_hold);

    // 4. Single switch long-hold (600 ms) fires immediately at 600 ms and suppresses release duplicate
    fs.reset();
    poll_n(0b0100u, 10u);  // debounced press FS3 (elapsed = 0)
    poll_n(0b0100u, 599u); // elapsed = 599 ms -> not yet triggered
    CHECK(!fs.pop_event(mask, long_hold));
    poll_n(0b0100u, 1u);   // elapsed = 600 ms -> long hold triggers
    CHECK(fs.pop_event(mask, long_hold));
    CHECK(mask == 0b0100u);
    CHECK(long_hold);
    poll_n(0b0100u, 100u); // keep holding
    poll_n(0b0000u, 20u);  // release -> no duplicate short press
    CHECK(!fs.pop_event(mask, long_hold));

    // 5. Paired chord tap (FS1 + FS2 pressed 30 ms apart, staggered release)
    fs.reset();
    poll_n(0b0001u, 10u); // FS1 debounced press (t=0)
    poll_n(0b0001u, 20u); // t=20
    poll_n(0b0011u, 10u); // FS2 debounced press at t=30 (within 60 ms chord window)
    poll_n(0b0011u, 80u); // both held
    poll_n(0b0010u, 10u); // FS1 releases first
    CHECK(!fs.pop_event(mask, long_hold));
    poll_n(0b0000u, 10u); // FS2 releases -> emits paired chord 0b0011
    CHECK(fs.pop_event(mask, long_hold));
    CHECK(mask == 0b0011u);
    CHECK(!long_hold);
    CHECK(!fs.pop_event(mask, long_hold));

    // 6. Paired chord long-hold (FS3 + FS4 held >= 600 ms)
    fs.reset();
    poll_n(0b0100u, 10u);  // FS3 debounced (t=0)
    poll_n(0b1100u, 10u);  // FS4 debounced (t=10, within 60 ms window)
    poll_n(0b1100u, 590u); // total elapsed = 600 ms -> long hold fires
    CHECK(fs.pop_event(mask, long_hold));
    CHECK(mask == 0b1100u);
    CHECK(long_hold);
    poll_n(0b0000u, 15u);  // release both -> no second event
    CHECK(!fs.pop_event(mask, long_hold));

    // 7. Partial release during chord hold prevents false chord long-hold
    fs.reset();
    poll_n(0b0011u, 10u);  // FS1+FS2 debounced simultaneously (t=0)
    poll_n(0b0011u, 190u); // t=190
    poll_n(0b0010u, 10u);  // FS1 releases at t=200 while FS2 stays down
    poll_n(0b0010u, 500u); // past 600 ms, FS1 is not held -> no long-hold event
    CHECK(!fs.pop_event(mask, long_hold));
    poll_n(0b0000u, 10u);  // FS2 releases -> emits short chord (0b0011, false)
    CHECK(fs.pop_event(mask, long_hold));
    CHECK(mask == 0b0011u);
    CHECK(!long_hold);

    // 8. Switch pressed AFTER 60 ms chord window does NOT merge into existing gesture
    fs.reset();
    poll_n(0b0001u, 10u); // FS1 debounced (t=0)
    poll_n(0b0001u, 70u); // t=70 -> chord window closed
    poll_n(0b0011u, 10u); // FS2 debounced at t=80 (outside window)
    poll_n(0b0000u, 10u); // both released
    CHECK(fs.pop_event(mask, long_hold));
    CHECK(mask == 0b0001u);
    CHECK(!long_hold);

    // 9. Two sequential taps queue in FIFO order and upper bits (4..7) are ignored
    fs.reset();
    poll_n(0xF1u, 10u); // FS1 + unused upper bits
    poll_n(0xF0u, 10u); // FS1 released
    poll_n(0x08u, 10u); // FS4 pressed
    poll_n(0x00u, 10u); // FS4 released
    CHECK(fs.pending_event_count() == 2u);
    CHECK(fs.pop_event(mask, long_hold) && mask == 0b0001u && !long_hold);
    CHECK(fs.pop_event(mask, long_hold) && mask == 0b1000u && !long_hold);
    CHECK(!fs.pop_event(mask, long_hold));
    return 0;
}

int test_panel_button_handler() {
    using arranger::config::PanelButton;
    using arranger::protocol::ButtonAction;
    using arranger::ui::PanelButtonEvent;
    using arranger::ui::PanelButtonHandler;

    PanelButtonHandler handler;
    handler.init();

    auto bit_of = [](PanelButton btn) -> uint16_t {
        return static_cast<uint16_t>(1u << static_cast<uint8_t>(btn));
    };
    auto poll_n = [&](uint16_t raw, uint32_t ms) {
        for (uint32_t i = 0; i < ms; ++i) {
            handler.poll_1ms(raw);
        }
    };

    PanelButtonEvent ev{};

    // 1. Debounce rejects glitches shorter than 10 ms
    poll_n(bit_of(PanelButton::StartStop), 9u);
    CHECK(handler.stable_mask() == 0u);
    poll_n(0u, 1u);
    poll_n(bit_of(PanelButton::StartStop), 9u);
    CHECK(!handler.pop_event(ev));

    // 2. Press, 600 ms long-hold (fired once), and release
    handler.reset();
    const uint16_t drums_push = bit_of(PanelButton::EncDrumsPush);
    poll_n(drums_push, 10u); // stabilizes pressed -> Pressed event
    CHECK(handler.is_pressed(PanelButton::EncDrumsPush));
    CHECK(handler.pop_event(ev));
    CHECK(ev.button_index == static_cast<uint8_t>(PanelButton::EncDrumsPush));
    CHECK(ev.action == ButtonAction::Pressed);
    CHECK(!ev.shift_held);
    CHECK(!handler.pop_event(ev));

    poll_n(drums_push, 599u); // elapsed = 599 ms -> no LongHold yet
    CHECK(!handler.pop_event(ev));
    poll_n(drums_push, 1u);   // elapsed = 600 ms -> LongHold fires
    CHECK(handler.pop_event(ev));
    CHECK(ev.button_index == static_cast<uint8_t>(PanelButton::EncDrumsPush));
    CHECK(ev.action == ButtonAction::LongHold);
    CHECK(!ev.shift_held);

    poll_n(drums_push, 200u); // stays held -> LongHold must NOT re-fire
    CHECK(!handler.pop_event(ev));

    poll_n(0u, 10u); // debounced release -> Released event
    CHECK(!handler.is_pressed(PanelButton::EncDrumsPush));
    CHECK(handler.pop_event(ev));
    CHECK(ev.button_index == static_cast<uint8_t>(PanelButton::EncDrumsPush));
    CHECK(ev.action == ButtonAction::Released);
    CHECK(!ev.shift_held);

    // 3. ShiftMenu modifier tracking (including simultaneous press on same tick)
    handler.reset();
    const uint16_t shift_bit = bit_of(PanelButton::ShiftMenu);
    const uint16_t fill1_bit = bit_of(PanelButton::Fill1);
    const uint16_t combo = static_cast<uint16_t>(shift_bit | fill1_bit);

    poll_n(combo, 10u); // Both ShiftMenu and Fill1 stabilize on the same tick
    CHECK(handler.is_shift_held());
    CHECK(handler.pending_event_count() == 2u);

    // Fill1 (bit 4) comes before ShiftMenu (bit 7) in scan order; Fill1 must ALREADY see shift_held=true
    CHECK(handler.pop_event(ev));
    CHECK(ev.button_index == static_cast<uint8_t>(PanelButton::Fill1));
    CHECK(ev.action == ButtonAction::Pressed);
    CHECK(ev.shift_held);

    // ShiftMenu's own event reports shift_held=false
    CHECK(handler.pop_event(ev));
    CHECK(ev.button_index == static_cast<uint8_t>(PanelButton::ShiftMenu));
    CHECK(ev.action == ButtonAction::Pressed);
    CHECK(!ev.shift_held);

    // Release Fill1 while ShiftMenu remains held -> Released carries shift_held=true
    poll_n(shift_bit, 10u);
    CHECK(handler.pop_event(ev));
    CHECK(ev.button_index == static_cast<uint8_t>(PanelButton::Fill1));
    CHECK(ev.action == ButtonAction::Released);
    CHECK(ev.shift_held);

    // Release ShiftMenu
    poll_n(0u, 10u);
    CHECK(!handler.is_shift_held());
    CHECK(handler.pop_event(ev));
    CHECK(ev.button_index == static_cast<uint8_t>(PanelButton::ShiftMenu));
    CHECK(ev.action == ButtonAction::Released);
    CHECK(!ev.shift_held);
    return 0;
}

int test_ui_protocol_and_link_loopback() {
    using namespace arranger::protocol;
    using arranger::ui::UiLinkClient;
    using arranger::ui_link::UiLinkHost;

    // 1. Over-length frame rejected by encoder and parser
    UiFrame invalid{};
    invalid.type = UiMsgType::Heartbeat;
    invalid.length = static_cast<uint8_t>(UiFrameSpec::kMaxPayloadBytes + 1u);
    std::array<uint8_t, UiFrameSpec::kMaxWireBytes> wire{};
    CHECK(encode_frame(invalid, wire) == 0u);

    UiFrameParser parser;
    UiFrame parsed{};
    // Leading noise + double sync byte (0xAA 0xAA 0x55) + invalid length (0x20)
    const uint8_t bad_len_stream[] = {0x12u, 0xAAu, 0xAAu, 0x55u, 0x04u, 0x20u};
    for (uint8_t b : bad_len_stream) {
        CHECK(!parser.feed(b, parsed));
    }
    CHECK(parser.framing_errors() == 1u);

    // 2. Payload containing sync bytes (0xAA, 0x55) parses cleanly
    const UiFrame sync_payload = make_set_leds_frame(0xAAu, 0x55u);
    const std::size_t sync_len = encode_frame(sync_payload, wire);
    CHECK(sync_len == 7u);

    bool got_frame = false;
    for (std::size_t i = 0; i < sync_len; ++i) {
        got_frame = parser.feed(wire[i], parsed);
        CHECK((i + 1u < sync_len) ? !got_frame : got_frame);
    }
    uint8_t led_steady = 0u;
    uint8_t led_blink = 0u;
    CHECK(decode_set_leds(parsed, led_steady, led_blink));
    CHECK(led_steady == 0xAAu && led_blink == 0x55u);

    // 3. Corrupted CRC increments crc_errors() and recovers on next valid frame
    wire[sync_len - 1u] ^= 0xFFu;
    for (std::size_t i = 0; i < sync_len; ++i) {
        CHECK(!parser.feed(wire[i], parsed));
    }
    CHECK(parser.crc_errors() == 1u);

    // 4. Bidirectional UiLinkClient (RP2040) <-> UiLinkHost (RP2350) loopback
    UiLinkClient client;
    UiLinkHost host;
    client.init();
    host.init();

    // Client -> Host: ButtonEvent, EncoderDelta (-3), FootswitchEvent (chord + hold), Heartbeat
    client.send_button_event(11u, ButtonAction::LongHold, true);
    client.send_encoder_delta(2u, -3);
    client.send_footswitch_event(0b0011u, true);
    client.send_heartbeat(42u, 0x1234u, 0x05u);

    std::array<uint8_t, 128> bus_buf{};
    const std::size_t c2h_bytes = client.drain_tx_bytes(bus_buf.data(), bus_buf.size());
    CHECK(c2h_bytes > 0u);
    CHECK(host.inject_rx_bytes(bus_buf.data(), c2h_bytes) == c2h_bytes);

    UiFrame rx{};
    uint8_t btn_idx = 0u;
    ButtonAction btn_act = ButtonAction::Pressed;
    bool btn_shift = false;
    CHECK(host.poll_frame(rx));
    CHECK(decode_button_event(rx, btn_idx, btn_act, btn_shift));
    CHECK(btn_idx == 11u && btn_act == ButtonAction::LongHold && btn_shift);

    uint8_t enc_idx = 0u;
    int8_t enc_delta = 0;
    CHECK(host.poll_frame(rx));
    CHECK(decode_encoder_delta(rx, enc_idx, enc_delta));
    CHECK(enc_idx == 2u && enc_delta == -3);

    uint8_t fs_mask = 0u;
    bool fs_hold = false;
    CHECK(host.poll_frame(rx));
    CHECK(decode_footswitch_event(rx, fs_mask, fs_hold));
    CHECK(fs_mask == 0b0011u && fs_hold);

    uint8_t hb_seq = 0u;
    uint16_t hb_btns = 0u;
    uint8_t hb_fs = 0u;
    CHECK(host.poll_frame(rx));
    CHECK(decode_heartbeat(rx, hb_seq, hb_btns, hb_fs));
    CHECK(hb_seq == 42u && hb_btns == 0x1234u && hb_fs == 0x05u);
    CHECK(!host.poll_frame(rx));
    CHECK(host.crc_errors() == 0u && host.framing_errors() == 0u);

    // Host -> Client: SetLeds + RequestSync
    host.send_led_mask(0xA5u, 0x0Fu);
    host.request_sync();

    const std::size_t h2c_bytes = host.drain_tx_bytes(bus_buf.data(), bus_buf.size());
    CHECK(h2c_bytes == 12u); // SetLeds (7 bytes) + RequestSync (5 bytes)
    CHECK(client.inject_rx_bytes(bus_buf.data(), h2c_bytes) == h2c_bytes);

    CHECK(client.poll_frame(rx));
    CHECK(decode_set_leds(rx, led_steady, led_blink));
    CHECK(led_steady == 0xA5u && led_blink == 0x0Fu);

    CHECK(client.poll_frame(rx));
    CHECK(rx.type == UiMsgType::RequestSync && rx.length == 0u);
    CHECK(!client.poll_frame(rx));
    CHECK(client.crc_errors() == 0u && client.framing_errors() == 0u);
    return 0;
}

int test_oled_framebuffer_and_ssd1309() {
    using arranger::display::OledFramebuffer;
    using arranger::display::Ssd1309Driver;

    // 1. Framebuffer pixel & geometry layout tests
    OledFramebuffer fb;
    fb.clear(false);
    fb.set_pixel(0u, 0u, true);
    fb.set_pixel(0u, 7u, true);
    fb.set_pixel(5u, 8u, true);    // page 1, bit 0
    fb.set_pixel(127u, 63u, true); // page 7, bit 7
    fb.set_pixel(128u, 0u, true);  // out-of-bounds ignored
    fb.set_pixel(0u, 64u, true);   // out-of-bounds ignored

    CHECK(fb.get_pixel(0u, 0u));
    CHECK(fb.get_pixel(0u, 7u));
    CHECK(!fb.get_pixel(0u, 1u));
    CHECK(fb.get_pixel(5u, 8u));
    CHECK(fb.get_pixel(127u, 63u));
    CHECK(!fb.get_pixel(128u, 0u));

    CHECK(fb.page_data(0u)[0] == 0x81u);   // bit 0 and bit 7 set
    CHECK(fb.page_data(1u)[5] == 0x01u);   // bit 0 set
    CHECK(fb.page_data(7u)[127] == 0x80u); // bit 7 set
    CHECK(fb.page_data(8u) == nullptr);

    fb.clear(false);
    fb.draw_rect(10u, 10u, 4u, 3u, true);
    CHECK(fb.get_pixel(10u, 10u) && fb.get_pixel(13u, 10u));
    CHECK(fb.get_pixel(10u, 12u) && fb.get_pixel(13u, 12u));
    CHECK(!fb.get_pixel(11u, 11u)); // hollow interior

    fb.fill_rect(126u, 62u, 10u, 10u, true); // clips cleanly at right/bottom edges
    CHECK(fb.get_pixel(126u, 62u) && fb.get_pixel(127u, 63u));

    // 2. SSD1309 init sequence (no SSD1306-only 0x8D charge pump)
    Ssd1309Driver oled;
    oled.init(0xA0u);
    CHECK(oled.bus().is_initialized());
    CHECK(oled.bus().reset_count() == 1u);
    CHECK(oled.is_display_on());
    CHECK(oled.contrast() == 0xA0u);
    CHECK(oled.bus().cmd_count() == 25u);

    const auto& init_cmds = oled.bus().cmd_log();
    CHECK(init_cmds[0] == 0xFDu && init_cmds[1] == 0x12u); // unlock
    CHECK(init_cmds[2] == 0xAEu);                          // display off during init
    CHECK(init_cmds[24] == 0xAFu);                         // display on at end
    for (std::size_t i = 0; i < oled.bus().cmd_count(); ++i) {
        CHECK(init_cmds[i] != 0x8Du); // SSD1309 has no internal charge pump
    }

    // 3. Runtime commands: contrast, screensaver, invert, flip
    oled.bus().clear_trace();
    oled.set_contrast(0x55u);
    oled.set_display_on(false);
    oled.set_inverted(true);
    oled.set_flipped(true);
    CHECK(oled.contrast() == 0x55u);
    CHECK(!oled.is_display_on());
    CHECK(oled.is_inverted());
    CHECK(oled.is_flipped());
    CHECK(oled.bus().cmd_count() == 6u);
    CHECK(oled.bus().cmd_log()[0] == 0x81u && oled.bus().cmd_log()[1] == 0x55u);
    CHECK(oled.bus().cmd_log()[2] == 0xAEu);
    CHECK(oled.bus().cmd_log()[3] == 0xA7u);
    CHECK(oled.bus().cmd_log()[4] == 0xA0u && oled.bus().cmd_log()[5] == 0xC0u);

    // 4. Full 8-page framebuffer flush (1024 bytes)
    oled.bus().clear_trace();
    oled.flush(fb);
    CHECK(oled.bus().cmd_count() == 24u); // 8 pages * 3 page/column command bytes
    CHECK(oled.bus().cmd_log()[0] == 0xB0u && oled.bus().cmd_log()[1] == 0x00u && oled.bus().cmd_log()[2] == 0x10u);
    CHECK(oled.bus().cmd_log()[21] == 0xB7u);
    CHECK(oled.bus().data_count() == OledFramebuffer::kBufferBytes);
    for (std::size_t i = 0; i < OledFramebuffer::kBufferBytes; ++i) {
        CHECK(oled.bus().data_log()[i] == fb.data()[i]);
    }
    return 0;
}

struct MockSdCard {
    static constexpr std::size_t kSectorCount = 4u;

    bool is_sdhc = true;
    uint32_t acmd41_busy_polls = 2u;
    bool app_cmd_next = false;
    bool saw_cmd16_512 = false;
    uint32_t last_read_addr = 0xFFFF'FFFFu;
    uint32_t last_write_addr = 0xFFFF'FFFFu;

    std::array<std::array<uint8_t, 512>, kSectorCount> sectors{};

    enum class RxMode : uint8_t { Idle, CmdArgs, SendResp, WriteWaitToken, WriteData, WriteCrc, WriteDataResp, WriteBusy };
    RxMode mode = RxMode::Idle;
    std::array<uint8_t, 6> cmd_buf{};
    std::size_t cmd_pos = 0u;

    std::array<uint8_t, 520> resp_buf{};
    std::size_t resp_len = 0u;
    std::size_t resp_pos = 0u;
    bool enter_write_after_resp = false;

    uint32_t active_sector = 0u;
    std::size_t write_pos = 0u;
    std::size_t write_crc_left = 0u;
    std::size_t busy_bytes_left = 0u;

    void queue_resp(const uint8_t* data, std::size_t len) noexcept {
        for (std::size_t i = 0; i < len; ++i) {
            resp_buf[i] = data[i];
        }
        resp_len = len;
        resp_pos = 0u;
        mode = RxMode::SendResp;
    }

    uint8_t transfer(uint8_t tx, bool cs_low) noexcept {
        if (!cs_low) {
            mode = RxMode::Idle;
            cmd_pos = 0u;
            return 0xFFu;
        }

        if (mode == RxMode::SendResp) {
            const uint8_t out = resp_buf[resp_pos++];
            if (resp_pos >= resp_len) {
                mode = enter_write_after_resp ? RxMode::WriteWaitToken : RxMode::Idle;
                enter_write_after_resp = false;
            }
            return out;
        }

        if (mode == RxMode::WriteWaitToken) {
            if (tx == 0xFEu) {
                mode = RxMode::WriteData;
                write_pos = 0u;
            }
            return 0xFFu;
        }

        if (mode == RxMode::WriteData) {
            if (active_sector < kSectorCount) {
                sectors[active_sector][write_pos] = tx;
            }
            ++write_pos;
            if (write_pos >= 512u) {
                mode = RxMode::WriteCrc;
                write_crc_left = 2u;
            }
            return 0xFFu;
        }

        if (mode == RxMode::WriteCrc) {
            --write_crc_left;
            if (write_crc_left == 0u) {
                mode = RxMode::WriteDataResp;
            }
            return 0xFFu;
        }

        if (mode == RxMode::WriteDataResp) {
            mode = RxMode::WriteBusy;
            busy_bytes_left = 3u;
            return 0xE5u; // Data accepted (low 5 bits == 0x05)
        }

        if (mode == RxMode::WriteBusy) {
            if (busy_bytes_left > 0u) {
                --busy_bytes_left;
                return 0x00u; // Card busy
            }
            mode = RxMode::Idle;
            return 0xFFu;
        }

        if (mode == RxMode::Idle) {
            if ((tx & 0xC0u) == 0x40u) {
                cmd_buf[0] = tx;
                cmd_pos = 1u;
                mode = RxMode::CmdArgs;
            }
            return 0xFFu;
        }

        // RxMode::CmdArgs
        cmd_buf[cmd_pos++] = tx;
        if (cmd_pos < 6u) {
            return 0xFFu;
        }

        const uint8_t cmd = static_cast<uint8_t>(cmd_buf[0] & 0x3Fu);
        const uint32_t arg =
            (static_cast<uint32_t>(cmd_buf[1]) << 24u) |
            (static_cast<uint32_t>(cmd_buf[2]) << 16u) |
            (static_cast<uint32_t>(cmd_buf[3]) << 8u) |
            static_cast<uint32_t>(cmd_buf[4]);
        mode = RxMode::Idle;
        cmd_pos = 0u;

        if (app_cmd_next && cmd == 41u) {
            app_cmd_next = false;
            const uint8_t r1 = (acmd41_busy_polls > 0u) ? (--acmd41_busy_polls, 0x01u) : 0x00u;
            const uint8_t resp[2] = {0xFFu, r1};
            queue_resp(resp, 2u);
            return 0xFFu;
        }
        app_cmd_next = false;

        switch (cmd) {
            case 0u: { // CMD0
                const uint8_t resp[2] = {0xFFu, 0x01u};
                queue_resp(resp, 2u);
                break;
            }
            case 8u: { // CMD8 -> R7
                const uint8_t resp[6] = {
                    0xFFu, 0x01u, 0x00u, 0x00u,
                    static_cast<uint8_t>((arg >> 8u) & 0x0Fu),
                    static_cast<uint8_t>(arg & 0xFFu)
                };
                queue_resp(resp, 6u);
                break;
            }
            case 55u: { // CMD55
                app_cmd_next = true;
                const uint8_t resp[1] = {0x01u};
                queue_resp(resp, 1u);
                break;
            }
            case 58u: { // CMD58 -> R3 OCR
                const uint8_t ccs = is_sdhc ? 0xC0u : 0x80u;
                const uint8_t resp[5] = {0x00u, ccs, 0xFFu, 0x80u, 0x00u};
                queue_resp(resp, 5u);
                break;
            }
            case 16u: { // CMD16
                if (arg == 512u) {
                    saw_cmd16_512 = true;
                }
                const uint8_t resp[1] = {0x00u};
                queue_resp(resp, 1u);
                break;
            }
            case 17u: { // CMD17 read single block
                last_read_addr = arg;
                const uint32_t lba = is_sdhc ? arg : (arg / 512u);
                resp_buf[0] = 0x00u; // R1 OK
                resp_buf[1] = 0xFFu; // 1 idle byte before data token
                resp_buf[2] = 0xFEu; // Start block token
                for (std::size_t i = 0; i < 512u; ++i) {
                    resp_buf[3u + i] = (lba < kSectorCount) ? sectors[lba][i] : 0x00u;
                }
                resp_buf[515] = 0xAAu; // dummy CRC16
                resp_buf[516] = 0x55u;
                resp_len = 517u;
                resp_pos = 0u;
                mode = RxMode::SendResp;
                break;
            }
            case 24u: { // CMD24 write single block
                last_write_addr = arg;
                active_sector = is_sdhc ? arg : (arg / 512u);
                const uint8_t resp[2] = {0xFFu, 0x00u};
                queue_resp(resp, 2u);
                enter_write_after_resp = true;
                break;
            }
            default: {
                const uint8_t resp[1] = {0x04u}; // Illegal command
                queue_resp(resp, 1u);
                break;
            }
        }
        return 0xFFu;
    }

    static uint8_t thunk(uint8_t tx, bool cs_low, void* ctx) {
        return static_cast<MockSdCard*>(ctx)->transfer(tx, cs_low);
    }
};

int test_sd_card_spi() {
    using arranger::config::BoardConfig;
    using arranger::storage::SdCardSpi;
    using arranger::storage::SdCardType;
    using arranger::storage::SdResult;
    using arranger::storage::SdStyleImporter;

    // 1. Verify SD specification CRC-7 command packets
    const auto cmd0 = SdCardSpi::make_command_packet(SdCardSpi::kCmd0GoIdleState, 0u);
    CHECK(cmd0[0] == 0x40u && cmd0[5] == 0x95u);
    const auto cmd8 = SdCardSpi::make_command_packet(SdCardSpi::kCmd8SendIfCond, 0x0000'01AAu);
    CHECK(cmd8[0] == 0x48u && cmd8[3] == 0x01u && cmd8[4] == 0xAAu && cmd8[5] == 0x87u);

    // 2. Card-absent rejection
    SdCardSpi sd;
    sd.init_bus();
    CHECK(sd.is_bus_initialized());
    sd.set_mock_card_present(false);
    CHECK(sd.initialize_card() == SdResult::NoCard);

    // 3. SDHC (block-addressed) init + 400 kHz -> 12 MHz ramp + sector write/read round-trip
    MockSdCard mock_sdhc{};
    mock_sdhc.is_sdhc = true;
    sd.set_mock_transport(&MockSdCard::thunk, &mock_sdhc);
    sd.set_mock_card_present(true);

    CHECK(sd.initialize_card() == SdResult::Ok);
    CHECK(sd.is_initialized());
    CHECK(sd.card_type() == SdCardType::SdV2Block);
    CHECK(sd.current_baud_hz() == BoardConfig::Mainboard::kSdRunBaudHz);

    std::array<uint8_t, 512> tx_sector{};
    std::array<uint8_t, 512> rx_sector{};
    for (std::size_t i = 0; i < tx_sector.size(); ++i) {
        tx_sector[i] = static_cast<uint8_t>((i * 3u + 17u) & 0xFFu);
    }

    CHECK(sd.write_sector(2u, tx_sector.data()) == SdResult::Ok);
    CHECK(mock_sdhc.last_write_addr == 2u); // Block addressing: addr == LBA
    CHECK(sd.read_sector(2u, rx_sector.data()) == SdResult::Ok);
    CHECK(mock_sdhc.last_read_addr == 2u);
    CHECK(rx_sector == tx_sector);
    CHECK(sd.sync() == SdResult::Ok);

    // Multi-sector write + read across LBA 0 and LBA 1
    std::array<uint8_t, 1024> multi_tx{};
    std::array<uint8_t, 1024> multi_rx{};
    for (std::size_t i = 0; i < multi_tx.size(); ++i) {
        multi_tx[i] = static_cast<uint8_t>((i ^ 0x5Au) & 0xFFu);
    }
    CHECK(sd.write_sectors(0u, multi_tx.data(), 2u) == SdResult::Ok);
    CHECK(sd.read_sectors(0u, multi_rx.data(), 2u) == SdResult::Ok);
    CHECK(multi_rx == multi_tx);

    // 4. SDSC v2 (byte-addressed): verifies CMD16(512) and addr = LBA * 512
    MockSdCard mock_sdsc{};
    mock_sdsc.is_sdhc = false;
    sd.deinitialize_card();
    CHECK(!sd.is_initialized());
    CHECK(sd.current_baud_hz() == BoardConfig::Mainboard::kSdInitBaudHz);

    sd.set_mock_transport(&MockSdCard::thunk, &mock_sdsc);
    CHECK(sd.initialize_card() == SdResult::Ok);
    CHECK(sd.card_type() == SdCardType::SdV2Byte);
    CHECK(mock_sdsc.saw_cmd16_512);

    CHECK(sd.write_sector(1u, tx_sector.data()) == SdResult::Ok);
    CHECK(mock_sdsc.last_write_addr == 512u); // Byte addressing: addr == LBA * 512
    CHECK(sd.read_sector(1u, rx_sector.data()) == SdResult::Ok);
    CHECK(mock_sdsc.last_read_addr == 512u);
    CHECK(rx_sector == tx_sector);

    // 5. SdStyleImporter mount/unmount lifecycle
    SdStyleImporter importer;
    importer.init();
    MockSdCard mock_imp{};
    importer.sd_card().set_mock_transport(&MockSdCard::thunk, &mock_imp);
    importer.sd_card().set_mock_card_present(true);
    CHECK(importer.is_card_present());
    CHECK(importer.mount());
    CHECK(importer.is_mounted());
    importer.unmount();
    CHECK(!importer.is_mounted());
    return 0;
}

} // namespace

int main() {
    if (test_tempo_accumulator() != 0) return 1;
    if (test_delivery_heap_and_ring_buffer() != 0) return 1;
    if (test_note_transposer_and_vlq() != 0) return 1;
    if (test_crc_helpers() != 0) return 1;
    if (test_shift_register_bus() != 0) return 1;
    if (test_encoder_bank() != 0) return 1;
    if (test_footswitch_handler() != 0) return 1;
    if (test_panel_button_handler() != 0) return 1;
    if (test_ui_protocol_and_link_loopback() != 0) return 1;
    if (test_oled_framebuffer_and_ssd1309() != 0) return 1;
    if (test_sd_card_spi() != 0) return 1;

    std::printf("All RP2350 MIDI Arranger host unit tests PASSED!\n");
    return 0;
}
