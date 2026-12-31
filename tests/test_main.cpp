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

} // namespace

int main() {
    if (test_tempo_accumulator() != 0) return 1;
    if (test_delivery_heap_and_ring_buffer() != 0) return 1;
    if (test_note_transposer_and_vlq() != 0) return 1;
    if (test_crc_helpers() != 0) return 1;

    std::printf("All RP2350 MIDI Arranger host unit tests PASSED!\n");
    return 0;
}
