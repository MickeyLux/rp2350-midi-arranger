#include <cstdio>
#include <cstdlib>
#include "config/BoardConfig.hpp"
#include "protocol/UiProtocol.hpp"
#include "midi/TempoAccumulator.hpp"
#include "midi/DeliveryHeap.hpp"
#include "midi/LockFreeRingBuffer.hpp"
#include "midi/ActiveNoteTracker.hpp"
#include "midi/Humanizer.hpp"
#include "midi/UartMidiOut.hpp"
#include "midi/UartMidiIn.hpp"
#include "midi/MidiSequencerEngine.hpp"
#include "arranger/NoteTransposer.hpp"
#include "arranger/ChordDetector.hpp"
#include "arranger/MidiSplitRouter.hpp"
#include "storage/Crc32.hpp"
#include "storage/SmfWriter.hpp"
#include "storage/SmfParser.hpp"
#include "storage/YamahaStyParser.hpp"
#include "storage/SdCardSpi.hpp"
#include "storage/Fat32Volume.hpp"
#include "storage/SdStyleImporter.hpp"
#include "display/OledFramebuffer.hpp"
#include "display/Ssd1309Driver.hpp"
#include "display/BitmapFont5x7.hpp"
#include "display/BitmapFontLarge14.hpp"
#include "display/UiRenderer.hpp"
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
    static constexpr std::size_t kSectorCount = 32u;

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

    // 5. SdStyleImporter init/unmount check (raw card without FAT32 rejects mount)
    SdStyleImporter importer;
    importer.init();
    MockSdCard mock_imp{};
    importer.sd_card().set_mock_transport(&MockSdCard::thunk, &mock_imp);
    importer.sd_card().set_mock_card_present(true);
    CHECK(importer.is_card_present());
    CHECK(!importer.mount()); // Blank card has no FAT32 boot sector
    CHECK(!importer.is_mounted());
    return 0;
}

// Helper to build a compact synthetic Yamaha SFF1 or SFF2 .sty byte buffer for unit tests.
std::size_t build_sample_sty(uint8_t* out, bool sff2) {
    std::size_t pos = 0u;
    auto push = [&](uint8_t b) { out[pos++] = b; };
    auto push_str = [&](const char* s) {
        while (*s != '\0') {
            push(static_cast<uint8_t>(*s++));
        }
    };
    auto push_be16 = [&](uint16_t v) {
        push(static_cast<uint8_t>((v >> 8u) & 0xFFu));
        push(static_cast<uint8_t>(v & 0xFFu));
    };
    auto push_be32 = [&](uint32_t v) {
        push(static_cast<uint8_t>((v >> 24u) & 0xFFu));
        push(static_cast<uint8_t>((v >> 16u) & 0xFFu));
        push(static_cast<uint8_t>((v >> 8u) & 0xFFu));
        push(static_cast<uint8_t>(v & 0xFFu));
    };
    auto push_vlq = [&](uint32_t v) {
        uint8_t buf[4]{};
        const std::size_t n = arranger::storage::SmfWriter::encode_vlq(v, buf);
        for (std::size_t i = 0u; i < n; ++i) {
            push(buf[i]);
        }
    };
    auto push_meta_text = [&](uint32_t delta, uint8_t type, const char* txt) {
        push_vlq(delta);
        push(0xFFu);
        push(type);
        std::size_t len = 0u;
        while (txt[len] != '\0') ++len;
        push_vlq(static_cast<uint32_t>(len));
        push_str(txt);
    };

    // 1. MThd: format 0, 1 track, 480 PPQN
    push_str("MThd");
    push_be32(6u);
    push_be16(0u);
    push_be16(1u);
    push_be16(480u);

    // 2. MTrk
    push_str("MTrk");
    const std::size_t trk_len_pos = pos;
    push_be32(0u); // patched below
    const std::size_t trk_body_start = pos;

    push_meta_text(0u, 0x03u, "PopRock");
    // Tempo: 128 BPM -> 60,000,000 / 128 = 468,750 us = 0x07270E
    push_vlq(0u);
    push(0xFFu); push(0x51u); push(0x03u);
    push(0x07u); push(0x27u); push(0x0Eu);
    // Time signature: 4/4
    push_vlq(0u);
    push(0xFFu); push(0x58u); push(0x04u);
    push(0x04u); push(0x02u); push(0x18u); push(0x08u);

    push_meta_text(0u, 0x06u, sff2 ? "SFF2" : "SFF1");
    push_meta_text(0u, 0x06u, "SInt");

    // Section Main A (starts at tick 0, length 960 ticks)
    push_meta_text(0u, 0x06u, "Main A");
    // Ch 10 (0x99) Kick note 36 at tick 0, gate 240
    push_vlq(0u);   push(0x99u); push(36u); push(110u);
    // Ch 11 (0x9A) Bass note 48 at tick 0, gate 480
    push_vlq(0u);   push(0x9Au); push(48u); push(100u);
    // Kick Note Off at tick 240 (0x89)
    push_vlq(240u); push(0x89u); push(36u); push(0u);
    // Bass Note Off at tick 480 (0x9A vel 0)
    push_vlq(240u); push(0x9Au); push(48u); push(0u);

    // Section Fill In AA at tick 960 (delta +480)
    push_meta_text(480u, 0x06u, "Fill In AA");
    push_vlq(0u);   push(0x99u); push(38u); push(120u);
    push_vlq(480u); push(0x89u); push(38u); push(0u);

    // End of Track
    push_vlq(0u); push(0xFFu); push(0x2Fu); push(0x00u);

    const uint32_t trk_len = static_cast<uint32_t>(pos - trk_body_start);
    out[trk_len_pos + 0u] = static_cast<uint8_t>((trk_len >> 24u) & 0xFFu);
    out[trk_len_pos + 1u] = static_cast<uint8_t>((trk_len >> 16u) & 0xFFu);
    out[trk_len_pos + 2u] = static_cast<uint8_t>((trk_len >> 8u) & 0xFFu);
    out[trk_len_pos + 3u] = static_cast<uint8_t>(trk_len & 0xFFu);

    // 3. Trailing CASM -> CSEG -> (Ctab for SFF1 or Ctb2 for SFF2)
    push_str("CASM");
    const std::size_t casm_len_pos = pos;
    push_be32(0u);
    const std::size_t casm_start = pos;

    push_str("CSEG");
    const std::size_t cseg_len_pos = pos;
    push_be32(0u);
    const std::size_t cseg_start = pos;

    if (!sff2) {
        // SFF1 Ctab (25 bytes): Ch 11 (10) Bass -> RootTrans, BassOn, low=28, high=55, RTR=PitchShift
        push_str("Ctab");
        push_be32(25u);
        push(10u); // source_channel = Ch 11 (0-based 10)
        push_str("Bass    ");
        push(10u); // dest_channel = Ch 11
        push(1u);  // editable
        push(0u); push(0u); // note mute
        push(0u); push(0u); push(0u); push(0u); push(0u); // chord mute
        push(0u);  // source_root = C
        push(0u);  // source_chord = Maj
        push(0u);  // NTR = RootTrans
        push(3u);  // NTT = BassOn
        push(55u); // note_high
        push(28u); // note_low
        push(1u);  // RTR = PitchShift
    } else {
        // SFF2 Ctb2 (44 bytes): Ch 15 (14) Phrase1 -> Acc3, Middle zone @ offset 28: Guitar, Melody, 48..84
        push_str("Ctb2");
        push_be32(44u);
        push(14u); // source_channel = Ch 15 (0-based 14)
        push_str("Phrase1 ");
        push(14u); // dest_channel = Ch 15
        push(1u);  // editable
        push(0u); push(0u); // note mute
        push(0u); push(0u); push(0u); push(0u); push(0u); // chord mute
        push(48u); // middle_low_limit
        push(84u); // middle_high_limit
        // Low zone (8 bytes @ 20..27)
        for (int i = 0; i < 8; ++i) push(0u);
        // Middle zone (8 bytes @ 28..35)
        push(2u);  // source_root = D
        push(1u);  // source_chord
        push(2u);  // NTR = Guitar
        push(1u);  // NTT = Melody
        push(84u); // note_high
        push(48u); // note_low
        push(3u);  // RTR = Retrigger
        push(0u);  // special
        // High zone (8 bytes @ 36..43)
        for (int i = 0; i < 8; ++i) push(0u);
    }

    const uint32_t cseg_len = static_cast<uint32_t>(pos - cseg_start);
    out[cseg_len_pos + 0u] = static_cast<uint8_t>((cseg_len >> 24u) & 0xFFu);
    out[cseg_len_pos + 1u] = static_cast<uint8_t>((cseg_len >> 16u) & 0xFFu);
    out[cseg_len_pos + 2u] = static_cast<uint8_t>((cseg_len >> 8u) & 0xFFu);
    out[cseg_len_pos + 3u] = static_cast<uint8_t>(cseg_len & 0xFFu);

    const uint32_t casm_len = static_cast<uint32_t>(pos - casm_start);
    out[casm_len_pos + 0u] = static_cast<uint8_t>((casm_len >> 24u) & 0xFFu);
    out[casm_len_pos + 1u] = static_cast<uint8_t>((casm_len >> 16u) & 0xFFu);
    out[casm_len_pos + 2u] = static_cast<uint8_t>((casm_len >> 8u) & 0xFFu);
    out[casm_len_pos + 3u] = static_cast<uint8_t>(casm_len & 0xFFu);

    return pos;
}

int test_smf_and_yamaha_sty_parser() {
    using namespace arranger::storage;

    // 1. Verify Option-A channel -> 5-encoder TrackGroup mapping
    CHECK(default_track_group_for_channel(8u) == TrackGroup::Drums);  // Ch 9
    CHECK(default_track_group_for_channel(9u) == TrackGroup::Drums);  // Ch 10
    CHECK(default_track_group_for_channel(10u) == TrackGroup::Bass);  // Ch 11
    CHECK(default_track_group_for_channel(11u) == TrackGroup::Acc1);  // Ch 12
    CHECK(default_track_group_for_channel(12u) == TrackGroup::Acc1);  // Ch 13
    CHECK(default_track_group_for_channel(13u) == TrackGroup::Acc2);  // Ch 14
    CHECK(default_track_group_for_channel(14u) == TrackGroup::Acc3);  // Ch 15
    CHECK(default_track_group_for_channel(15u) == TrackGroup::Acc3);  // Ch 16

    // 2. Parse SFF1 .sty (SMF0 + CASM/Ctab) with event extraction
    std::array<uint8_t, 512> sty_buf{};
    const std::size_t sff1_size = build_sample_sty(sty_buf.data(), false);

    YamahaStyParser parser;
    StyleHeader hdr{};
    std::array<RamMidiEvent, 32> events{};
    std::array<StyleSectionSlice, kStyleSectionCount> slices{};

    const auto res1 = parser.parse(sty_buf.data(), sff1_size, hdr, events.data(), events.size(), &slices);
    CHECK(res1.ok);
    CHECK(!res1.is_sff2);
    CHECK(res1.has_casm);
    CHECK(res1.sections_found == 2u);
    CHECK(res1.events_imported == 3u); // 2 notes in Main A + 1 note in Fill In AA
    CHECK(hdr.ppqn == 480u);
    CHECK(hdr.default_bpm == 128u);
    CHECK(hdr.time_sig_num == 4u && hdr.time_sig_den == 4u);
    CHECK(hdr.name[0] == 'P' && hdr.name[6] == 'k' && hdr.name[7] == '\0');
    CHECK(hdr.crc32 != 0u);

    const uint16_t main_a_bit = static_cast<uint16_t>(1u << static_cast<uint8_t>(StyleSectionId::MainA));
    const uint16_t fill_aa_bit = static_cast<uint16_t>(1u << static_cast<uint8_t>(StyleSectionId::FillAA));
    CHECK((hdr.section_mask & main_a_bit) != 0u);
    CHECK((hdr.section_mask & fill_aa_bit) != 0u);

    // Check CASM Ctab rule for Bass (slot 2 = Ch 11)
    const auto& bass_rule = hdr.track_rules[2];
    CHECK(bass_rule.source_channel == 10u && bass_rule.dest_channel == 10u);
    CHECK(bass_rule.group == TrackGroup::Bass);
    CHECK(bass_rule.ntr == NoteTranspositionRule::RootTrans);
    CHECK(bass_rule.ntt == NoteTranspositionTable::BassOn);
    CHECK(bass_rule.note_low == 28u && bass_rule.note_high == 55u);
    CHECK(bass_rule.rtr == RetriggerRule::PitchShift);

    // Check Main A slice & paired gate_ticks
    const auto& main_a = slices[static_cast<std::size_t>(StyleSectionId::MainA)];
    CHECK(main_a.event_offset == 0u && main_a.event_count == 2u && main_a.length_ticks == 960u);
    CHECK(events[0].status == 0x99u && events[0].data1 == 36u && events[0].gate_ticks == 240u && events[0].track == 1u);
    CHECK(events[1].status == 0x9Au && events[1].data1 == 48u && events[1].gate_ticks == 480u && events[1].track == 2u);

    const auto& fill_aa = slices[static_cast<std::size_t>(StyleSectionId::FillAA)];
    CHECK(fill_aa.event_offset == 2u && fill_aa.event_count == 1u && fill_aa.length_ticks == 480u);
    CHECK(events[2].tick == 0u && events[2].data1 == 38u && events[2].gate_ticks == 480u);

    // 3. Parse SFF2 .sty (CASM/Ctb2 Middle zone)
    const std::size_t sff2_size = build_sample_sty(sty_buf.data(), true);
    StyleHeader hdr2{};
    const auto res2 = parser.parse(sty_buf.data(), sff2_size, hdr2);
    CHECK(res2.ok);
    CHECK(res2.is_sff2);
    CHECK(res2.has_casm);
    const auto& phr1_rule = hdr2.track_rules[6]; // slot 6 = Ch 15 (0-based 14)
    CHECK(phr1_rule.dest_channel == 14u);
    CHECK(phr1_rule.group == TrackGroup::Acc3);
    CHECK(phr1_rule.source_root == 2u);
    CHECK(phr1_rule.ntr == NoteTranspositionRule::Guitar);
    CHECK(phr1_rule.ntt == NoteTranspositionTable::Melody);
    CHECK(phr1_rule.note_low == 48u && phr1_rule.note_high == 84u);
    CHECK(phr1_rule.rtr == RetriggerRule::Retrigger);
    return 0;
}

void format_mock_fat32_disk(MockSdCard& disk, const uint8_t* sty_data, std::size_t sty_len) {
    for (auto& sec : disk.sectors) {
        sec.fill(0u);
    }
    auto wr16 = [](uint8_t* p, uint16_t v) {
        p[0] = static_cast<uint8_t>(v & 0xFFu);
        p[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
    };
    auto wr32 = [](uint8_t* p, uint32_t v) {
        p[0] = static_cast<uint8_t>(v & 0xFFu);
        p[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
        p[2] = static_cast<uint8_t>((v >> 16u) & 0xFFu);
        p[3] = static_cast<uint8_t>((v >> 24u) & 0xFFu);
    };
    auto set_fat = [&](uint32_t cl, uint32_t val) {
        // FAT1 at LBA 3..4, FAT2 at LBA 5..6
        const uint32_t sec_off = (cl * 4u) / 512u;
        const std::size_t byte_off = static_cast<std::size_t>((cl * 4u) % 512u);
        wr32(&disk.sectors[3u + sec_off][byte_off], val);
        wr32(&disk.sectors[5u + sec_off][byte_off], val);
    };

    // LBA 0: MBR with 1 FAT32 LBA partition (type 0x0C) starting at LBA 1 (31 sectors)
    disk.sectors[0][446u + 4u] = 0x0Cu;
    wr32(&disk.sectors[0][446u + 8u], 1u);
    wr32(&disk.sectors[0][446u + 12u], 31u);
    disk.sectors[0][510] = 0x55u;
    disk.sectors[0][511] = 0xAAu;

    // LBA 1: FAT32 VBR (reserved=2 -> FAT1 @ LBA 3, FAT2 @ LBA 5, Data @ LBA 7, spc=1)
    auto& vbr = disk.sectors[1];
    wr16(&vbr[11], 512u); // bytes_per_sector
    vbr[13] = 1u;         // sectors_per_cluster
    wr16(&vbr[14], 2u);   // reserved_sectors
    vbr[16] = 2u;         // num_fats
    wr16(&vbr[17], 0u);   // root_entry_count (0 for FAT32)
    wr16(&vbr[22], 0u);   // sectors_per_fat16 (0 for FAT32)
    wr32(&vbr[32], 31u);  // total_sectors32
    wr32(&vbr[36], 2u);   // sectors_per_fat32
    wr32(&vbr[44], 2u);   // root_cluster = 2
    vbr[510] = 0x55u;
    vbr[511] = 0xAAu;

    // FAT entries: cluster 0/1 reserved, cluster 2 = Root Dir, cluster 3 = STYLES dir,
    // cluster 4 -> 5 = ROCK8BT.STY (2 clusters if > 512B, or 1 cluster)
    set_fat(0u, 0x0FFF'FFF8u);
    set_fat(1u, 0x0FFF'FFFFu);
    set_fat(2u, 0x0FFF'FFFFu); // Root dir (LBA 7)
    set_fat(3u, 0x0FFF'FFFFu); // STYLES subdir (LBA 8)
    set_fat(4u, 5u);           // ROCK8BT.STY cluster 1 -> cluster 5
    set_fat(5u, 0x0FFF'FFFFu); // ROCK8BT.STY cluster 2 (EOC)

    // Root directory (LBA 7):
    // Slot 0: Deleted entry (0xE5)
    disk.sectors[7][0] = 0xE5u;
    // Slot 1: LFN entry (attr 0x0F) - must be skipped
    disk.sectors[7][32u + 0u] = 0x41u;
    disk.sectors[7][32u + 11u] = 0x0Fu;
    // Slot 2: STYLES subdirectory -> cluster 3
    const char dir_name[12] = "STYLES     ";
    for (std::size_t i = 0u; i < 11u; ++i) disk.sectors[7][64u + i] = static_cast<uint8_t>(dir_name[i]);
    disk.sectors[7][64u + 11u] = 0x10u; // Directory attribute
    wr16(&disk.sectors[7][64u + 26u], 3u);

    // STYLES directory (LBA 8): Slot 0 = ROCK8BT.STY -> cluster 4
    const char sty_name[12] = "ROCK8BT STY";
    for (std::size_t i = 0u; i < 11u; ++i) disk.sectors[8][i] = static_cast<uint8_t>(sty_name[i]);
    disk.sectors[8][11] = 0x20u; // Archive
    wr16(&disk.sectors[8][26], 4u);
    wr32(&disk.sectors[8][28], static_cast<uint32_t>(sty_len));

    // Write STY file payload into cluster 4 (LBA 9) and cluster 5 (LBA 10)
    for (std::size_t i = 0u; i < sty_len && i < 1024u; ++i) {
        disk.sectors[9u + (i / 512u)][i % 512u] = sty_data[i];
    }
}

int test_fat32_volume_and_importer() {
    using namespace arranger::storage;

    // Build a sample SFF1 style and pad it to 600 bytes to test 2-cluster FAT32 chain reads
    std::array<uint8_t, 700> sty_file{};
    const std::size_t raw_sty_len = build_sample_sty(sty_file.data(), false);
    const std::size_t padded_sty_len = 600u;
    CHECK(raw_sty_len < padded_sty_len);

    MockSdCard disk{};
    format_mock_fat32_disk(disk, sty_file.data(), padded_sty_len);

    SdStyleImporter importer;
    importer.init();
    importer.sd_card().set_mock_transport(&MockSdCard::thunk, &disk);
    importer.sd_card().set_mock_card_present(true);

    CHECK(importer.mount());
    CHECK(importer.is_mounted());
    CHECK(importer.volume().root_cluster() == 2u);

    // 1. Enumerate root directory (skips deleted & LFN entries, finds STYLES dir)
    std::size_t root_count = 0u;
    CHECK(importer.volume().list_root([&](const Fat32DirEntry& e) noexcept -> bool {
        ++root_count;
        return e.is_directory;
    }));
    CHECK(root_count == 1u);

    // 2. Subdirectory lookup + multi-cluster style import directly from FAT32 SD
    Fat32DirEntry sty_entry{};
    CHECK(importer.volume().find_file("/STYLES/rock8bt.sty", sty_entry));
    CHECK(Fat32Volume::has_extension(sty_entry.name, "sty"));
    CHECK(sty_entry.file_size == padded_sty_len);

    std::array<uint8_t, 1024> scratch{};
    StyleHeader hdr{};
    const auto parse_res = importer.import_style("/STYLES/ROCK8BT.STY", scratch.data(), scratch.size(), hdr);
    CHECK(parse_res.ok);
    CHECK(parse_res.has_casm);
    CHECK(hdr.default_bpm == 128u);

    // 3. Create new multi-cluster SysEx export file in root & read it back
    std::array<uint8_t, 600> syx_tx{};
    syx_tx[0] = 0xF0u;
    for (std::size_t i = 1u; i < 599u; ++i) {
        syx_tx[i] = static_cast<uint8_t>(i & 0x7Fu);
    }
    syx_tx[599] = 0xF7u;

    CHECK(importer.save_root_file("DUMP01.SYX", syx_tx.data(), syx_tx.size()));
    std::array<uint8_t, 600> syx_rx{};
    std::size_t read_len = 0u;
    CHECK(importer.load_file("DUMP01.SYX", syx_rx.data(), syx_rx.size(), read_len));
    CHECK(read_len == syx_tx.size());
    CHECK(syx_rx == syx_tx);

    // 4. Overwrite existing file with shorter payload
    const std::array<uint8_t, 5> syx_short = {0xF0u, 0x43u, 0x10u, 0x01u, 0xF7u};
    CHECK(importer.save_root_file("DUMP01.SYX", syx_short.data(), syx_short.size()));
    CHECK(importer.load_file("DUMP01.SYX", syx_rx.data(), syx_rx.size(), read_len));
    CHECK(read_len == syx_short.size());
    for (std::size_t i = 0u; i < syx_short.size(); ++i) {
        CHECK(syx_rx[i] == syx_short[i]);
    }

    importer.unmount();
    CHECK(!importer.is_mounted());
    return 0;
}

int test_midi_uart_humanizer_and_sequencer() {
    using namespace arranger::midi;
    using namespace arranger::storage;

    // 1. UartMidiOut: real-time priority over note bursts + Running Status
    UartMidiOut midi_out;
    midi_out.init();
    CHECK(midi_out.send_message(0x90u, 60u, 100u, 3u));
    CHECK(midi_out.send_message(0x90u, 64u, 110u, 3u)); // Running status omits second 0x90
    CHECK(midi_out.send_realtime(0xF8u));               // Must jump ahead of normal queue
    midi_out.flush();

    std::array<uint8_t, 16> tx_bytes{};
    std::size_t tx_n = 0u;
    while (tx_n < tx_bytes.size() && midi_out.pop_host_tx_byte(tx_bytes[tx_n])) {
        ++tx_n;
    }
    CHECK(tx_n == 6u);
    CHECK(tx_bytes[0] == 0xF8u); // Real-time first!
    CHECK(tx_bytes[1] == 0x90u && tx_bytes[2] == 60u && tx_bytes[3] == 100u);
    CHECK(tx_bytes[4] == 64u && tx_bytes[5] == 110u);

    // 2. UartMidiIn: Running Status with interleaved 0xF8 + SysEx capture
    UartMidiIn midi_in;
    midi_in.init();
    midi_in.set_sysex_capture_enabled(true);

    InboundMidiMessage msg{};
    const uint8_t in_stream[] = {0x90u, 60u, 0xF8u, 100u, 64u, 90u, 0xF0u, 0x43u, 0x10u, 0xF7u};
    int decoded_msgs = 0;
    for (uint8_t b : in_stream) {
        if (midi_in.feed_byte(b, msg)) {
            ++decoded_msgs;
            if (decoded_msgs == 1) {
                CHECK(msg.status == 0x90u && msg.data1 == 60u && msg.data2 == 100u);
            } else if (decoded_msgs == 2) {
                CHECK(msg.status == 0x90u && msg.data1 == 64u && msg.data2 == 90u);
            }
        }
    }
    CHECK(decoded_msgs == 2);
    uint8_t rt = 0u;
    CHECK(midi_in.pop_realtime(rt) && rt == 0xF8u);
    uint8_t sx = 0u;
    CHECK(midi_in.pop_sysex_byte(sx) && sx == 0xF0u);
    CHECK(midi_in.pop_sysex_byte(sx) && sx == 0x43u);
    CHECK(midi_in.pop_sysex_byte(sx) && sx == 0x10u);
    CHECK(midi_in.pop_sysex_byte(sx) && sx == 0xF7u);

    // 3. Humanizer determinism & velocity/timing clamping
    Humanizer hum;
    hum.seed(12345u);
    HumanizeTrackConfig hcfg{};
    hcfg.enabled = true;
    hcfg.max_timing_jitter_us = 4'000;
    hcfg.max_velocity_jitter = 10u;
    hcfg.lookahead_us = 10'000u;
    hum.set_track_config(1u, hcfg);

    uint64_t fire_us = 0u;
    uint8_t vel = 0u;
    hum.humanize_note_on(1u, 125u, 100'000u, fire_us, vel);
    CHECK(fire_us >= 106'000u && fire_us <= 114'000u);
    CHECK(vel >= 115u && vel <= 127u);

    // 4. MidiSequencerEngine: Clock, NoteTransposer, Gate Note-Off, TrackGroup Mute/Solo
    midi_out.init();
    MidiSequencerEngine seq;
    seq.init(midi_out, 480u, 120.0);

    // 2 events at tick 0: Drums (track 1 = Ch 10, note 36) + Bass (track 2 = Ch 11, note 48, gate 120)
    const std::array<RamMidiEvent, 2> pattern = {{
        {0u, 120u, 0x99u, 36u, 100u, 1u},
        {0u, 120u, 0x9Au, 48u, 100u, 2u}
    }};
    seq.set_active_section(SectionPatternView{pattern.data(), pattern.size(), 480u});

    arranger::arranger::Chord g_maj{};
    g_maj.root = 7u; // G
    g_maj.bass = 7u;
    g_maj.valid = true;
    seq.set_chord(g_maj);

    CHECK(seq.post_command(SequencerCommand{SequencerCommand::Type::Play, 0u, 0u}));

    // Step across 1 quarter note (500,000 us at 120 BPM) in 1 ms increments
    bool saw_start = false;
    uint32_t clock_count = 0u;
    bool saw_drum_on = false;
    bool saw_bass_g3_on = false;
    bool saw_bass_g3_off = false;

    UartMidiIn rx_verify;
    rx_verify.init();

    for (uint64_t t_us = 1000u; t_us <= 500'000u; t_us += 1000u) {
        seq.step(t_us);
        uint8_t b = 0u;
        while (midi_out.pop_host_tx_byte(b)) {
            if (b == 0xFAu) saw_start = true;
            if (b == 0xF8u) ++clock_count;
            InboundMidiMessage decoded{};
            if (rx_verify.feed_byte(b, decoded)) {
                if (decoded.status == 0x99u && decoded.data1 == 36u && decoded.data2 > 0u) {
                    saw_drum_on = true;
                }
                if (decoded.status == 0x9Au && decoded.data1 == 55u && decoded.data2 > 0u) {
                    saw_bass_g3_on = true; // C3 (48) transposed to G3 (55)
                }
                if (decoded.status == 0x8Au && decoded.data1 == 55u) {
                    saw_bass_g3_off = true;
                }
            }
        }
    }

    CHECK(saw_start);
    CHECK(clock_count == 24u);
    CHECK(saw_drum_on);
    CHECK(saw_bass_g3_on);
    CHECK(saw_bass_g3_off);

    // Test TrackGroup Mute (Drums muted -> only Bass plays) and Solo (Drums solo -> only Drums play)
    seq.set_group_mute(TrackGroup::Drums, true);
    CHECK(!seq.is_group_audible(TrackGroup::Drums));
    CHECK(seq.is_group_audible(TrackGroup::Bass));
    seq.set_group_solo(TrackGroup::Drums, true);
    CHECK(seq.is_group_audible(TrackGroup::Drums));
    CHECK(!seq.is_group_audible(TrackGroup::Bass));

    // Stop emits 0xFC and clears playing state
    CHECK(seq.post_command(SequencerCommand{SequencerCommand::Type::Stop, 0u, 0u}));
    seq.step(501'000u);
    CHECK(!seq.is_playing());
    bool saw_stop = false;
    uint8_t stop_b = 0u;
    while (midi_out.pop_host_tx_byte(stop_b)) {
        if (stop_b == 0xFCu) saw_stop = true;
    }
    CHECK(saw_stop);
    return 0;
}

int test_chord_detector_and_split_router() {
    using namespace arranger::arranger;
    using arranger::midi::InboundMidiMessage;

    // 1. ChordDetector Fingered mode: inversions, 7ths, sus4, dim, aug, octave doubling, sustain & hold
    ChordDetector det;
    det.set_split_note(59u); // B3 (StyleDrive split)
    det.set_hold_enabled(true);
    det.set_mode(ChordRecognitionMode::Fingered);

    // Stray 1-finger touch in Fingered mode does NOT trigger a chord
    det.note_on(48u); // C3
    CHECK(!det.current_chord().valid);

    // First inversion C Major (E2=40, G2=43, C3=48) -> root=C(0), bass=E(4), Major
    det.reset();
    det.note_on(40u);
    det.note_on(43u);
    det.note_on(48u);
    CHECK(det.current_chord().valid);
    CHECK(det.current_chord().root == 0u);
    CHECK(det.current_chord().bass == 4u);
    CHECK(det.current_chord().quality == ChordQuality::Major);

    char name[12]{};
    ChordDetector::format_chord_name(det.current_chord(), name);
    CHECK(name[0] == 'C' && name[1] == '/' && name[2] == 'E' && name[3] == '\0');

    // Hold keeps chord valid after all keys released
    det.note_off(40u);
    det.note_off(43u);
    det.note_off(48u);
    CHECK(det.current_chord().valid && det.current_chord().root == 0u);

    // Hold OFF clears valid flag on release
    det.set_hold_enabled(false);
    CHECK(!det.current_chord().valid);

    // Minor 7th (A2=45, C3=48, E3=52, G3=55) -> Am7
    det.note_on(45u);
    det.note_on(48u);
    det.note_on(52u);
    det.note_on(55u);
    CHECK(det.current_chord().valid);
    CHECK(det.current_chord().root == 9u && det.current_chord().quality == ChordQuality::Minor7);
    ChordDetector::format_chord_name(det.current_chord(), name);
    CHECK(name[0] == 'A' && name[1] == 'm' && name[2] == '7' && name[3] == '\0');

    // Sustain pedal holds Am7 even after releasing physical keys, then clears on pedal up (hold=OFF)
    det.set_sustain(true);
    det.note_off(45u);
    det.note_off(48u);
    det.note_off(52u);
    det.note_off(55u);
    CHECK(det.current_chord().valid && det.current_chord().root == 9u);
    det.set_sustain(false);
    CHECK(!det.current_chord().valid);

    // Octave doubling: hold C2(36) + C3(48) + E2(40) + G2(43), release C3(48) -> C Major stays intact
    det.note_on(36u);
    det.note_on(40u);
    det.note_on(43u);
    det.note_on(48u);
    det.note_off(48u);
    CHECK(det.current_chord().valid && det.current_chord().root == 0u && det.current_chord().bass == 0u);
    det.reset();

    // Easy mode: single key G2 (43) -> G Major
    det.set_mode(ChordRecognitionMode::Easy);
    det.note_on(43u);
    CHECK(det.current_chord().valid && det.current_chord().root == 7u &&
          det.current_chord().quality == ChordQuality::Major);

    // Notes above split point (C4 = 60 > B3 = 59) ignored by ChordDetector
    det.reset();
    det.note_on(60u);
    CHECK(!det.current_chord().valid);

    // 2. StyleDrive MidiSplitRouter: Ch 1 split at B3 (59), Sync-Start, Thru filtering & stuck-note guard
    MidiSplitRouter router;
    router.init(0u, 59u, true, true, ChordRecognitionMode::Fingered);
    router.set_sync_start_armed(true);

    // Note <= B3 (59) on Ch 1 -> consumed by ChordDetector (NOT forwarded to Synth)
    auto r1 = router.route(InboundMidiMessage{0x90u, 48u, 100u, 3u}); // C3
    CHECK(!r1.forward_thru && !r1.trigger_sync_start);
    auto r2 = router.route(InboundMidiMessage{0x90u, 52u, 100u, 3u}); // E3 -> C Major recognized!
    CHECK(!r2.forward_thru && r2.chord_changed && r2.trigger_sync_start);
    CHECK(!router.sync_start_armed()); // Disarmed automatically after triggering once
    CHECK(router.current_chord().root == 0u && router.current_chord().quality == ChordQuality::Major);

    // Note > B3 (C4 = 60) on Ch 1 -> forwarded via Soft-Thru to Synth (does NOT change chord)
    auto r3 = router.route(InboundMidiMessage{0x90u, 60u, 110u, 3u});
    CHECK(r3.forward_thru && !r3.chord_changed);

    // Live split-point change mid-note (raise split to C5 = 72 while C4 = 60 is held):
    // Note Off for C4 MUST STILL forward to Thru so the synth never gets a stuck note!
    router.set_split_note(72u);
    auto r4 = router.route(InboundMidiMessage{0x80u, 60u, 0u, 3u});
    CHECK(r4.forward_thru);

    // Messages on another channel (Ch 2 = 0x91) always pass through untouched
    auto r5 = router.route(InboundMidiMessage{0x91u, 36u, 90u, 3u});
    CHECK(r5.forward_thru && !r5.chord_changed);

    // Sustain pedal (CC 64) on Ch 1 updates ChordDetector AND passes through to Synth
    auto r6 = router.route(InboundMidiMessage{0xB0u, 64u, 127u, 3u});
    CHECK(r6.forward_thru);
    return 0;
}

int test_bitmap_font_and_ui_renderer() {
    using namespace arranger::display;
    using namespace arranger::arranger;

    auto count_lit_pixels = [](const OledFramebuffer& fb, uint8_t x0, uint8_t y0, uint8_t x1, uint8_t y1) {
        uint32_t count = 0u;
        for (uint8_t y = y0; y <= y1; ++y) {
            for (uint8_t x = x0; x <= x1; ++x) {
                if (fb.get_pixel(x, y)) {
                    ++count;
                }
            }
        }
        return count;
    };

    // 1. BitmapFont5x7 & native BitmapFontLarge14 measurements and rendering
    CHECK(BitmapFont5x7::measure_width_1x("BPM") == 17u);
    // Tabular 9px digits: "128" == "000" == 9 + 2 + 9 + 2 + 9 = 31 px
    CHECK(BitmapFontLarge14::measure_width("128") == 31u);
    CHECK(BitmapFontLarge14::measure_width("000") == 31u);
    // Proportional chord width: "Cmaj7" fits cleanly in left chord zone (< 74 px)
    CHECK(BitmapFontLarge14::measure_width("Cmaj7") == 49u);

    OledFramebuffer fb;
    fb.clear(false);
    BitmapFontLarge14::draw_text(fb, 0u, 0u, "j");
    // Verify true descender on native 14px 'j' reaches row 13
    CHECK(fb.get_pixel(0u, 13u));

    // Verify right-edge clipping in BitmapFontLarge14
    fb.clear(false);
    BitmapFontLarge14::draw_text(fb, 60u, 0u, "Cmaj7", true, 8u, 76u);
    CHECK(count_lit_pixels(fb, 76u, 0u, 127u, 13u) == 0u);

    // 2. MainLive screen: 2x Chord, 2x BPM + small "BPM", Humanizer ON vs OFF checkbox, 5 track bars
    UiRenderer renderer;
    UiViewState state{};
    state.screen = UiScreen::MainLive;
    state.bpm = 128u;
    state.playing = true;
    state.beat_index = 1u;
    state.hold_enabled = true;
    state.sd_mounted = true;
    state.current_chord = Chord{0u, 0u, ChordQuality::Major7, true}; // Cmaj7
    state.groups[0].level_pct = 120u;
    state.groups[1].muted = true;
    state.groups[4].soloed = true;

    // Humanizer OFF -> hollow 5x5 checkbox at (101..105, 29..33): center pixel (103, 31) is OFF
    state.humanizer_enabled = false;
    renderer.render(fb, state);
    CHECK(fb.get_pixel(101u, 29u));
    CHECK(!fb.get_pixel(103u, 31u));
    // Large 2x BPM region (x = 79..126, y = 11..24) and small "BPM" below (x = 80..97, y = 28..34)
    CHECK(count_lit_pixels(fb, 79u, 11u, 126u, 24u) > 60u);
    CHECK(count_lit_pixels(fb, 80u, 28u, 97u, 34u) > 20u);
    // Large 2x Chord region (x = 2..74, y = 11..24)
    CHECK(count_lit_pixels(fb, 2u, 11u, 74u, 24u) > 80u);

    // Humanizer ON -> filled 5x5 checkbox at (101..105, 29..33): center pixel (103, 31) is ON
    state.humanizer_enabled = true;
    renderer.render(fb, state);
    CHECK(fb.get_pixel(103u, 31u));

    // 3. SongArranger screen with Guitar Solo badge
    state.screen = UiScreen::SongArranger;
    state.next_chord = Chord{7u, 7u, ChordQuality::Seventh, true}; // G7
    state.guitar_solo_active = true;
    renderer.render(fb, state);
    CHECK(fb.get_pixel(47u, 27u)); // Inverted SOLO badge border lit

    // 4. Scrollable Menu screen (7 items, selection scrolled to index 6)
    state.screen = UiScreen::Menu;
    state.menu_count = 7u;
    state.menu_selected = 6u;
    for (std::size_t i = 0u; i < state.menu_count; ++i) {
        state.menu_items[i].label[0] = 'I';
        state.menu_items[i].label[1] = static_cast<char>('1' + i);
        state.menu_items[i].label[2] = '\0';
        state.menu_items[i].value[0] = 'O';
        state.menu_items[i].value[1] = 'N';
        state.menu_items[i].value[2] = '\0';
    }
    renderer.render(fb, state);
    // Bottom visible row (row 4 @ y = 50..58) is selected -> inverted background at x = 0, y = 50
    CHECK(fb.get_pixel(0u, 50u));

    // 5. Progress dialog screen (50%)
    state.screen = UiScreen::Progress;
    state.progress_pct = 50u;
    renderer.render(fb, state);
    CHECK(fb.get_pixel(12u, 44u));   // Left half of progress bar filled
    CHECK(!fb.get_pixel(110u, 44u)); // Right half of progress bar unfilled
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
    if (test_smf_and_yamaha_sty_parser() != 0) return 1;
    if (test_fat32_volume_and_importer() != 0) return 1;
    if (test_midi_uart_humanizer_and_sequencer() != 0) return 1;
    if (test_chord_detector_and_split_router() != 0) return 1;
    if (test_bitmap_font_and_ui_renderer() != 0) return 1;

    std::printf("All RP2350 MIDI Arranger host unit tests PASSED!\n");
    return 0;
}
