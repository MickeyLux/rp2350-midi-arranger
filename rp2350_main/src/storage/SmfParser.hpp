#pragma once

#include <cstddef>
#include <cstdint>

namespace arranger::storage {

/**
 * @brief Decoded Standard MIDI File event delivered to SmfParser callbacks.
 */
struct SmfEvent {
    enum class Kind : uint8_t {
        Channel = 0,
        Meta = 1,
        SysEx = 2
    };

    Kind kind = Kind::Channel;
    uint32_t abs_tick = 0u;
    uint8_t status = 0u;         ///< MIDI status byte (0x80..0xEF for Channel, 0xFF for Meta, 0xF0/0xF7 for SysEx).
    uint8_t meta_type = 0u;      ///< Meta event type byte when kind == Meta.
    uint8_t data1 = 0u;          ///< First data byte for Channel events.
    uint8_t data2 = 0u;          ///< Second data byte for 3-byte Channel events.
    uint8_t channel_length = 0u; ///< 2 or 3 bytes for Channel events.
    const uint8_t* payload = nullptr; ///< Pointer into source buffer for Meta / SysEx payload.
    std::size_t payload_length = 0u;
};

/**
 * @brief Shared Standard MIDI File (Format 0/1) parser used by both
 *        YamahaStyParser (.sty) and linear SMF (.mid) playback.
 *
 * Strictly zero-allocation and bounds-checked against truncated or malformed inputs.
 */
class SmfParser {
public:
    struct Header {
        uint16_t format = 0u;
        uint16_t track_count = 0u;
        uint16_t division_ppqn = 480u;
        std::size_t first_track_offset = 0u;
    };

    static constexpr uint16_t read_be16(const uint8_t* p) noexcept {
        return static_cast<uint16_t>(
            (static_cast<uint16_t>(p[0]) << 8u) | static_cast<uint16_t>(p[1]));
    }

    static constexpr uint32_t read_be32(const uint8_t* p) noexcept {
        return (static_cast<uint32_t>(p[0]) << 24u) |
               (static_cast<uint32_t>(p[1]) << 16u) |
               (static_cast<uint32_t>(p[2]) << 8u) |
               static_cast<uint32_t>(p[3]);
    }

    /**
     * @brief Decodes a MIDI Variable-Length Quantity (1..4 bytes) starting at @p offset.
     */
    static bool read_vlq(
        const uint8_t* data,
        std::size_t size,
        std::size_t& offset,
        uint32_t& out_value) noexcept {
        uint32_t val = 0u;
        for (std::size_t i = 0; i < 4u; ++i) {
            if (offset >= size) {
                return false;
            }
            const uint8_t b = data[offset++];
            val = (val << 7u) | static_cast<uint32_t>(b & 0x7Fu);
            if ((b & 0x80u) == 0u) {
                out_value = val;
                return true;
            }
        }
        return false; // Overlong VLQ (> 4 bytes)
    }

    /**
     * @brief Parses the SMF MThd chunk at the start of @p data.
     */
    bool parse_header(const uint8_t* data, std::size_t size, Header& out_header) const noexcept {
        if (data == nullptr || size < 14u) {
            return false;
        }
        if (data[0] != 'M' || data[1] != 'T' || data[2] != 'h' || data[3] != 'd') {
            return false;
        }
        const uint32_t chunk_len = read_be32(&data[4]);
        if (chunk_len < 6u || (8u + static_cast<std::size_t>(chunk_len)) > size) {
            return false;
        }

        const uint16_t format = read_be16(&data[8]);
        const uint16_t tracks = read_be16(&data[10]);
        const uint16_t division = read_be16(&data[12]);

        // Reject unsupported SMF format > 2 or SMPTE timecode division (bit 15 set).
        if (format > 2u || tracks == 0u || (division & 0x8000u) != 0u || division == 0u) {
            return false;
        }

        out_header.format = format;
        out_header.track_count = tracks;
        out_header.division_ppqn = division;
        out_header.first_track_offset = 8u + static_cast<std::size_t>(chunk_len);
        return true;
    }

    /**
     * @brief Locates the first MTrk chunk starting at @p start_offset.
     * @param[out] out_track_data Pointer to MTrk payload bytes.
     * @param[out] out_track_size Length of MTrk payload bytes.
     * @param[out] out_next_offset Byte offset immediately following this MTrk chunk.
     */
    bool find_next_track(
        const uint8_t* data,
        std::size_t size,
        std::size_t start_offset,
        const uint8_t*& out_track_data,
        std::size_t& out_track_size,
        std::size_t& out_next_offset) const noexcept {
        std::size_t pos = start_offset;
        while (pos + 8u <= size) {
            const uint32_t len = read_be32(&data[pos + 4u]);
            const std::size_t body_start = pos + 8u;
            if (len > (size - body_start)) {
                return false;
            }
            if (data[pos] == 'M' && data[pos + 1u] == 'T' &&
                data[pos + 2u] == 'r' && data[pos + 3u] == 'k') {
                out_track_data = &data[body_start];
                out_track_size = static_cast<std::size_t>(len);
                out_next_offset = body_start + static_cast<std::size_t>(len);
                return true;
            }
            pos = body_start + static_cast<std::size_t>(len);
        }
        return false;
    }

    /**
     * @brief Iterates all MIDI, Meta, and SysEx events in a single MTrk payload.
     * @param on_event Callable `void(const SmfEvent&)`.
     */
    template <typename EventCallback>
    bool parse_track(
        const uint8_t* track_data,
        std::size_t track_size,
        EventCallback&& on_event) const noexcept {
        if (track_data == nullptr) {
            return false;
        }

        std::size_t pos = 0u;
        uint32_t abs_tick = 0u;
        uint8_t running_status = 0u;

        while (pos < track_size) {
            uint32_t delta = 0u;
            if (!read_vlq(track_data, track_size, pos, delta)) {
                return false;
            }
            abs_tick += delta;

            if (pos >= track_size) {
                return false;
            }

            uint8_t status = track_data[pos];
            if ((status & 0x80u) != 0u) {
                ++pos;
                if (status < 0xF0u) {
                    running_status = status;
                } else if (status < 0xF8u) {
                    running_status = 0u;
                }
            } else {
                if (running_status == 0u) {
                    return false;
                }
                status = running_status;
            }

            if (status == 0xFFu) {
                if (pos >= track_size) {
                    return false;
                }
                const uint8_t meta_type = track_data[pos++];
                uint32_t meta_len = 0u;
                if (!read_vlq(track_data, track_size, pos, meta_len)) {
                    return false;
                }
                if (meta_len > (track_size - pos)) {
                    return false;
                }

                SmfEvent ev{};
                ev.kind = SmfEvent::Kind::Meta;
                ev.abs_tick = abs_tick;
                ev.status = 0xFFu;
                ev.meta_type = meta_type;
                ev.payload = &track_data[pos];
                ev.payload_length = static_cast<std::size_t>(meta_len);
                pos += static_cast<std::size_t>(meta_len);

                on_event(ev);
                if (meta_type == 0x2Fu) { // End of Track
                    return true;
                }
            } else if (status == 0xF0u || status == 0xF7u) {
                uint32_t sysex_len = 0u;
                if (!read_vlq(track_data, track_size, pos, sysex_len)) {
                    return false;
                }
                if (sysex_len > (track_size - pos)) {
                    return false;
                }

                SmfEvent ev{};
                ev.kind = SmfEvent::Kind::SysEx;
                ev.abs_tick = abs_tick;
                ev.status = status;
                ev.payload = &track_data[pos];
                ev.payload_length = static_cast<std::size_t>(sysex_len);
                pos += static_cast<std::size_t>(sysex_len);

                on_event(ev);
            } else if (status >= 0x80u && status <= 0xEFu) {
                const uint8_t hi = static_cast<uint8_t>(status & 0xF0u);
                const uint8_t data_bytes = (hi == 0xC0u || hi == 0xD0u) ? 1u : 2u;
                if (pos + data_bytes > track_size) {
                    return false;
                }

                SmfEvent ev{};
                ev.kind = SmfEvent::Kind::Channel;
                ev.abs_tick = abs_tick;
                ev.status = status;
                ev.data1 = track_data[pos++];
                ev.data2 = (data_bytes == 2u) ? track_data[pos++] : 0u;
                ev.channel_length = static_cast<uint8_t>(1u + data_bytes);
                on_event(ev);
            } else {
                // Unexpected System Common / Real-Time byte in SMF stream
                return false;
            }
        }
        return true;
    }
};

} // namespace arranger::storage
