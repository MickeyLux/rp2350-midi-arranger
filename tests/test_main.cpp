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

    std::printf("All RP2350 MIDI Arranger host unit tests PASSED!\n");
    return 0;
}
