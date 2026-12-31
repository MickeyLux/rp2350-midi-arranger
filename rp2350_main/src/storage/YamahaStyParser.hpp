#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include "Crc32.hpp"
#include "SmfParser.hpp"
#include "StyleFormat.hpp"

namespace arranger::storage {

/**
 * @brief Parses Yamaha SFF1/SFF2 (.sty) files (SMF0 + CASM/CSEG/Ctab/Ctb2 chunks)
 *        into the internal RAM/Flash StyleFormat without dynamic allocation.
 *
 * Preserves all 8 individual Yamaha style MIDI channels (Ch 9..16, 0-based 8..15)
 * internally while mapping each track onto the 5 front-panel encoder groups (Option A):
 *   Drums (Ch 9+10), Bass (Ch 11), Acc1 (Ch 12+13), Acc2 (Ch 14), Acc3 (Ch 15+16).
 */
class YamahaStyParser {
public:
    struct ParseResult {
        bool ok = false;
        bool is_sff2 = false;
        bool has_casm = false;
        uint16_t sections_found = 0u;
        uint32_t events_imported = 0u;
        bool event_buffer_truncated = false;
    };

    /**
     * @brief Parses @p sty_bytes into @p out_header and optionally extracts section events.
     *
     * @param sty_bytes Pointer to raw .sty file bytes.
     * @param size Byte length of @p sty_bytes.
     * @param[out] out_header Populated style header (metadata, section_mask, track_rules, crc32).
     * @param[out] out_events Optional caller-provided fixed array for extracted RamMidiEvent entries.
     * @param max_events Capacity of @p out_events (0 if only header parsing is required).
     * @param[out] out_slices Optional per-section event offset/count/length table (16 entries).
     */
    ParseResult parse(
        const uint8_t* sty_bytes,
        std::size_t size,
        StyleHeader& out_header,
        RamMidiEvent* out_events = nullptr,
        std::size_t max_events = 0u,
        std::array<StyleSectionSlice, kStyleSectionCount>* out_slices = nullptr) const noexcept {
        ParseResult result{};
        out_header = StyleHeader{};
        init_default_track_rules(out_header.track_rules);
        if (out_slices != nullptr) {
            out_slices->fill(StyleSectionSlice{});
        }

        SmfParser::Header smf_hdr{};
        if (!smf_parser_.parse_header(sty_bytes, size, smf_hdr)) {
            return result;
        }
        out_header.ppqn = smf_hdr.division_ppqn;

        // Locate MTrk(s) and remember where trailing Yamaha chunks (CASM, OTS, etc.) start.
        const uint8_t* main_track_data = nullptr;
        std::size_t main_track_size = 0u;
        std::size_t next_offset = smf_hdr.first_track_offset;
        for (uint16_t t = 0u; t < smf_hdr.track_count; ++t) {
            const uint8_t* trk_ptr = nullptr;
            std::size_t trk_len = 0u;
            if (!smf_parser_.find_next_track(sty_bytes, size, next_offset, trk_ptr, trk_len, next_offset)) {
                return result;
            }
            if (t == 0u) {
                main_track_data = trk_ptr;
                main_track_size = trk_len;
            }
        }
        if (main_track_data == nullptr) {
            return result;
        }

        // 1. Parse trailing CASM chunk first so track routing/channel maps are known during event import.
        parse_trailing_chunks(sty_bytes, size, next_offset, out_header, result);

        // 2. Parse SMF0 track events, markers, tempo, time signature, and section slices.
        struct OpenNote {
            bool active = false;
            uint8_t channel = 0u;
            uint8_t note = 0u;
            std::size_t event_index = 0u;
            uint32_t start_tick = 0u;
        };
        std::array<OpenNote, 64> open_notes{};

        bool in_section = false;
        StyleSectionId current_section = StyleSectionId::MainA;
        uint32_t section_start_tick = 0u;
        uint32_t section_event_start = 0u;
        uint32_t last_abs_tick = 0u;
        bool tempo_set = false;
        bool time_sig_set = false;

        auto close_current_section = [&](uint32_t end_tick) noexcept {
            if (!in_section) {
                return;
            }
            const uint32_t length_ticks = (end_tick > section_start_tick) ? (end_tick - section_start_tick) : 0u;
            // Close any dangling Note On events at the section boundary.
            if (out_events != nullptr) {
                for (auto& on : open_notes) {
                    if (on.active) {
                        const uint32_t gate = (end_tick > on.start_tick) ? (end_tick - on.start_tick) : 1u;
                        out_events[on.event_index].gate_ticks = gate;
                        on.active = false;
                    }
                }
            } else {
                for (auto& on : open_notes) {
                    on.active = false;
                }
            }

            const std::size_t sec_idx = static_cast<std::size_t>(current_section);
            if (out_slices != nullptr && sec_idx < kStyleSectionCount) {
                (*out_slices)[sec_idx].event_offset = section_event_start;
                (*out_slices)[sec_idx].event_count = result.events_imported - section_event_start;
                (*out_slices)[sec_idx].length_ticks = length_ticks;
            }
            in_section = false;
        };

        const bool track_ok = smf_parser_.parse_track(
            main_track_data,
            main_track_size,
            [&](const SmfEvent& ev) noexcept {
                last_abs_tick = ev.abs_tick;

                if (ev.kind == SmfEvent::Kind::Meta) {
                    if (ev.meta_type == 0x03u && out_header.name[0] == '\0' && ev.payload_length > 0u) {
                        copy_style_name(ev.payload, ev.payload_length, out_header.name);
                    } else if (ev.meta_type == 0x51u && !tempo_set && ev.payload_length == 3u) {
                        const uint32_t us_per_qn =
                            (static_cast<uint32_t>(ev.payload[0]) << 16u) |
                            (static_cast<uint32_t>(ev.payload[1]) << 8u) |
                            static_cast<uint32_t>(ev.payload[2]);
                        if (us_per_qn > 0u) {
                            const uint32_t bpm = (60'000'000u + (us_per_qn / 2u)) / us_per_qn;
                            if (bpm >= 20u && bpm <= 300u) {
                                out_header.default_bpm = static_cast<uint16_t>(bpm);
                                tempo_set = true;
                            }
                        }
                    } else if (ev.meta_type == 0x58u && !time_sig_set && ev.payload_length >= 2u) {
                        const uint8_t num = ev.payload[0];
                        const uint8_t den_pow = ev.payload[1];
                        if (num > 0u && den_pow <= 5u) {
                            out_header.time_sig_num = num;
                            out_header.time_sig_den = static_cast<uint8_t>(1u << den_pow);
                            time_sig_set = true;
                        }
                    } else if (ev.meta_type == 0x06u && ev.payload_length > 0u) {
                        if (equals_ascii(ev.payload, ev.payload_length, "SFF2")) {
                            result.is_sff2 = true;
                            return;
                        }
                        if (equals_ascii(ev.payload, ev.payload_length, "SFF1") ||
                            equals_ascii(ev.payload, ev.payload_length, "SInt")) {
                            return;
                        }

                        StyleSectionId sec_id = StyleSectionId::Reserved;
                        if (match_section_marker(ev.payload, ev.payload_length, sec_id)) {
                            close_current_section(ev.abs_tick);

                            current_section = sec_id;
                            section_start_tick = ev.abs_tick;
                            section_event_start = result.events_imported;
                            in_section = true;

                            const uint16_t bit = static_cast<uint16_t>(1u << static_cast<uint8_t>(sec_id));
                            if ((out_header.section_mask & bit) == 0u) {
                                out_header.section_mask = static_cast<uint16_t>(out_header.section_mask | bit);
                                ++result.sections_found;
                            }
                        }
                    } else if (ev.meta_type == 0x2Fu) {
                        close_current_section(ev.abs_tick);
                    }
                    return;
                }

                if (ev.kind != SmfEvent::Kind::Channel || !in_section) {
                    return;
                }

                const uint8_t hi = static_cast<uint8_t>(ev.status & 0xF0u);
                const uint8_t src_ch = static_cast<uint8_t>(ev.status & 0x0Fu);
                const uint8_t track_idx = resolve_track_index(out_header.track_rules, src_ch);
                const uint8_t dst_ch = out_header.track_rules[track_idx].dest_channel;

                // Pair Note Off (0x8n or 0x9n with vel==0) with earlier open Note On.
                const bool is_note_off = (hi == 0x80u) || (hi == 0x90u && ev.data2 == 0u);
                if (is_note_off) {
                    if (out_events != nullptr) {
                        for (auto& on : open_notes) {
                            if (on.active && on.channel == src_ch && on.note == ev.data1) {
                                const uint32_t gate =
                                    (ev.abs_tick > on.start_tick) ? (ev.abs_tick - on.start_tick) : 1u;
                                out_events[on.event_index].gate_ticks = gate;
                                on.active = false;
                                break;
                            }
                        }
                    }
                    return;
                }

                if (out_events != nullptr) {
                    if (result.events_imported >= max_events) {
                        result.event_buffer_truncated = true;
                        return;
                    }
                    const std::size_t idx = static_cast<std::size_t>(result.events_imported);
                    RamMidiEvent& dst = out_events[idx];
                    dst.tick = ev.abs_tick - section_start_tick;
                    dst.gate_ticks = 0u;
                    dst.status = static_cast<uint8_t>(hi | (dst_ch & 0x0Fu));
                    dst.data1 = ev.data1;
                    dst.data2 = ev.data2;
                    dst.track = track_idx;

                    if (hi == 0x90u && ev.data2 > 0u) {
                        for (auto& on : open_notes) {
                            if (!on.active) {
                                on.active = true;
                                on.channel = src_ch;
                                on.note = ev.data1;
                                on.event_index = idx;
                                on.start_tick = ev.abs_tick;
                                break;
                            }
                        }
                    }
                }
                ++result.events_imported;
            });

        if (!track_ok) {
            return result;
        }
        close_current_section(last_abs_tick);

        // Compute header CRC-32 over header fields (with crc32 field zeroed).
        out_header.crc32 = 0u;
        out_header.crc32 = compute_crc32(
            reinterpret_cast<const uint8_t*>(&out_header),
            sizeof(StyleHeader));

        result.ok = true;
        return result;
    }

private:
    static void init_default_track_rules(std::array<CasmTrackRule, kStyleTrackCount>& rules) noexcept {
        for (std::size_t i = 0; i < kStyleTrackCount; ++i) {
            const uint8_t ch = static_cast<uint8_t>(8u + i); // Standard Yamaha Ch 9..16 (0-based 8..15)
            CasmTrackRule& r = rules[i];
            r.source_channel = ch;
            r.dest_channel = ch;
            r.source_root = 0u; // C
            r.source_chord = 0u;
            r.group = default_track_group_for_channel(ch);
            if (r.group == TrackGroup::Drums) {
                r.ntr = NoteTranspositionRule::RootFixed;
                r.ntt = NoteTranspositionTable::Bypass;
            } else {
                r.ntr = NoteTranspositionRule::RootTrans;
                r.ntt = NoteTranspositionTable::Chord;
            }
            r.rtr = RetriggerRule::PitchShift;
            r.note_low = 0u;
            r.note_high = 127u;
        }
    }

    static uint8_t resolve_track_index(
        const std::array<CasmTrackRule, kStyleTrackCount>& rules,
        uint8_t src_ch) noexcept {
        for (std::size_t i = 0; i < kStyleTrackCount; ++i) {
            if (rules[i].source_channel == src_ch) {
                return static_cast<uint8_t>(i);
            }
        }
        if (src_ch >= 8u && src_ch <= 15u) {
            return static_cast<uint8_t>(src_ch - 8u);
        }
        return static_cast<uint8_t>(src_ch & 0x07u);
    }

    static bool is_fourcc(const uint8_t* p, const char tag[5]) noexcept {
        return p[0] == static_cast<uint8_t>(tag[0]) &&
               p[1] == static_cast<uint8_t>(tag[1]) &&
               p[2] == static_cast<uint8_t>(tag[2]) &&
               p[3] == static_cast<uint8_t>(tag[3]);
    }

    static bool equals_ascii(const uint8_t* data, std::size_t len, const char* literal) noexcept {
        std::size_t lit_len = 0u;
        while (literal[lit_len] != '\0') {
            ++lit_len;
        }
        if (len != lit_len) {
            return false;
        }
        for (std::size_t i = 0; i < len; ++i) {
            if (data[i] != static_cast<uint8_t>(literal[i])) {
                return false;
            }
        }
        return true;
    }

    static void copy_style_name(const uint8_t* src, std::size_t len, char (&dst)[24]) noexcept {
        const std::size_t n = (len < 23u) ? len : 23u;
        for (std::size_t i = 0; i < n; ++i) {
            dst[i] = static_cast<char>(src[i]);
        }
        dst[n] = '\0';
    }

    static bool match_section_marker(
        const uint8_t* text,
        std::size_t len,
        StyleSectionId& out_id) noexcept {
        if (equals_ascii(text, len, "Intro A")) { out_id = StyleSectionId::IntroA; return true; }
        if (equals_ascii(text, len, "Intro B")) { out_id = StyleSectionId::IntroB; return true; }
        if (equals_ascii(text, len, "Intro C")) { out_id = StyleSectionId::IntroC; return true; }
        if (equals_ascii(text, len, "Main A")) { out_id = StyleSectionId::MainA; return true; }
        if (equals_ascii(text, len, "Main B")) { out_id = StyleSectionId::MainB; return true; }
        if (equals_ascii(text, len, "Main C")) { out_id = StyleSectionId::MainC; return true; }
        if (equals_ascii(text, len, "Main D")) { out_id = StyleSectionId::MainD; return true; }
        if (equals_ascii(text, len, "Fill In AA")) { out_id = StyleSectionId::FillAA; return true; }
        if (equals_ascii(text, len, "Fill In BB")) { out_id = StyleSectionId::FillBB; return true; }
        if (equals_ascii(text, len, "Fill In CC")) { out_id = StyleSectionId::FillCC; return true; }
        if (equals_ascii(text, len, "Fill In DD")) { out_id = StyleSectionId::FillDD; return true; }
        if (equals_ascii(text, len, "Fill In BA") || equals_ascii(text, len, "Break")) {
            out_id = StyleSectionId::Break;
            return true;
        }
        if (equals_ascii(text, len, "Ending A")) { out_id = StyleSectionId::EndingA; return true; }
        if (equals_ascii(text, len, "Ending B")) { out_id = StyleSectionId::EndingB; return true; }
        if (equals_ascii(text, len, "Ending C")) { out_id = StyleSectionId::EndingC; return true; }
        return false;
    }

    static NoteTranspositionRule map_ntr(uint8_t raw) noexcept {
        switch (raw) {
            case 0u: return NoteTranspositionRule::RootTrans;
            case 1u: return NoteTranspositionRule::RootFixed;
            case 2u: return NoteTranspositionRule::Guitar;
            default: return NoteTranspositionRule::RootTrans;
        }
    }

    static NoteTranspositionTable map_ntt_sff1(uint8_t raw) noexcept {
        switch (raw) {
            case 0u: return NoteTranspositionTable::Bypass;
            case 1u: return NoteTranspositionTable::Melody;
            case 2u: return NoteTranspositionTable::Chord;
            case 3u: return NoteTranspositionTable::BassOn;
            case 4u: return NoteTranspositionTable::MelodicMinor;
            case 5u: return NoteTranspositionTable::HarmonicMinor;
            default: return NoteTranspositionTable::Chord;
        }
    }

    static NoteTranspositionTable map_ntt_sff2(uint8_t raw) noexcept {
        if ((raw & 0x80u) != 0u) {
            return NoteTranspositionTable::BassOn;
        }
        switch (raw & 0x7Fu) {
            case 0u: return NoteTranspositionTable::Bypass;
            case 1u: return NoteTranspositionTable::Melody;
            case 2u: return NoteTranspositionTable::Chord;
            case 3u:
            case 4u: return NoteTranspositionTable::MelodicMinor;
            case 5u:
            case 6u: return NoteTranspositionTable::HarmonicMinor;
            default: return NoteTranspositionTable::Chord;
        }
    }

    static RetriggerRule map_rtr(uint8_t raw) noexcept {
        if (raw <= static_cast<uint8_t>(RetriggerRule::NoteGenerator)) {
            return static_cast<RetriggerRule>(raw);
        }
        return RetriggerRule::PitchShift;
    }

    static void store_casm_rule(
        std::array<CasmTrackRule, kStyleTrackCount>& rules,
        const CasmTrackRule& rule) noexcept {
        const std::size_t slot =
            (rule.dest_channel >= 8u && rule.dest_channel <= 15u)
                ? static_cast<std::size_t>(rule.dest_channel - 8u)
                : static_cast<std::size_t>(rule.dest_channel & 0x07u);
        rules[slot] = rule;
    }

    static void parse_ctab(
        const uint8_t* body,
        std::size_t len,
        StyleHeader& out_header) noexcept {
        if (len < 25u) {
            return;
        }
        CasmTrackRule rule{};
        rule.source_channel = static_cast<uint8_t>(body[0] & 0x0Fu);
        rule.dest_channel = static_cast<uint8_t>(body[9] & 0x0Fu);
        rule.source_root = static_cast<uint8_t>(body[18] % 12u);
        rule.source_chord = body[19];
        rule.ntr = map_ntr(body[20]);
        rule.ntt = map_ntt_sff1(body[21]);
        uint8_t hi_lim = static_cast<uint8_t>(body[22] & 0x7Fu);
        uint8_t lo_lim = static_cast<uint8_t>(body[23] & 0x7Fu);
        if (lo_lim > hi_lim) {
            const uint8_t tmp = lo_lim;
            lo_lim = hi_lim;
            hi_lim = tmp;
        }
        rule.note_low = lo_lim;
        rule.note_high = hi_lim;
        rule.rtr = map_rtr(body[24]);
        rule.group = default_track_group_for_channel(rule.dest_channel);
        store_casm_rule(out_header.track_rules, rule);
    }

    static void parse_ctb2(
        const uint8_t* body,
        std::size_t len,
        StyleHeader& out_header) noexcept {
        // SFF2 Ctb2: 20-byte header + up to 3x 8-byte zones (Low @ 20, Mid @ 28, High @ 36).
        if (len < 28u) {
            return;
        }
        const std::size_t zone_off = (len >= 36u) ? 28u : 20u;
        CasmTrackRule rule{};
        rule.source_channel = static_cast<uint8_t>(body[0] & 0x0Fu);
        rule.dest_channel = static_cast<uint8_t>(body[9] & 0x0Fu);
        rule.source_root = static_cast<uint8_t>(body[zone_off + 0u] % 12u);
        rule.source_chord = body[zone_off + 1u];
        rule.ntr = map_ntr(body[zone_off + 2u]);
        rule.ntt = map_ntt_sff2(body[zone_off + 3u]);
        uint8_t hi_lim = static_cast<uint8_t>(body[zone_off + 4u] & 0x7Fu);
        uint8_t lo_lim = static_cast<uint8_t>(body[zone_off + 5u] & 0x7Fu);
        if (lo_lim > hi_lim) {
            const uint8_t tmp = lo_lim;
            lo_lim = hi_lim;
            hi_lim = tmp;
        }
        rule.note_low = lo_lim;
        rule.note_high = hi_lim;
        rule.rtr = map_rtr(body[zone_off + 6u]);
        rule.group = default_track_group_for_channel(rule.dest_channel);
        store_casm_rule(out_header.track_rules, rule);
    }

    static void parse_cseg(
        const uint8_t* cseg_data,
        std::size_t cseg_len,
        StyleHeader& out_header,
        ParseResult& result) noexcept {
        std::size_t pos = 0u;
        while (pos + 8u <= cseg_len) {
            const uint32_t sub_len = SmfParser::read_be32(&cseg_data[pos + 4u]);
            const std::size_t body = pos + 8u;
            if (sub_len > (cseg_len - body)) {
                break;
            }
            if (is_fourcc(&cseg_data[pos], "Ctab")) {
                parse_ctab(&cseg_data[body], static_cast<std::size_t>(sub_len), out_header);
            } else if (is_fourcc(&cseg_data[pos], "Ctb2")) {
                result.is_sff2 = true;
                parse_ctb2(&cseg_data[body], static_cast<std::size_t>(sub_len), out_header);
            }
            pos = body + static_cast<std::size_t>(sub_len);
        }
    }

    static void parse_trailing_chunks(
        const uint8_t* data,
        std::size_t size,
        std::size_t start_offset,
        StyleHeader& out_header,
        ParseResult& result) noexcept {
        std::size_t pos = start_offset;
        while (pos + 8u <= size) {
            const uint32_t chunk_len = SmfParser::read_be32(&data[pos + 4u]);
            const std::size_t body = pos + 8u;
            if (chunk_len > (size - body)) {
                break;
            }
            if (is_fourcc(&data[pos], "CASM")) {
                result.has_casm = true;
                const uint8_t* casm = &data[body];
                const std::size_t casm_len = static_cast<std::size_t>(chunk_len);
                std::size_t cpos = 0u;
                while (cpos + 8u <= casm_len) {
                    const uint32_t seg_len = SmfParser::read_be32(&casm[cpos + 4u]);
                    const std::size_t seg_body = cpos + 8u;
                    if (seg_len > (casm_len - seg_body)) {
                        break;
                    }
                    if (is_fourcc(&casm[cpos], "CSEG")) {
                        parse_cseg(&casm[seg_body], static_cast<std::size_t>(seg_len), out_header, result);
                    }
                    cpos = seg_body + static_cast<std::size_t>(seg_len);
                }
            }
            pos = body + static_cast<std::size_t>(chunk_len);
        }
    }

    SmfParser smf_parser_{};
};

} // namespace arranger::storage
