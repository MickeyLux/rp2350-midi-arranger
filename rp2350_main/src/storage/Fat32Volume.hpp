#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include "SdCardSpi.hpp"

namespace arranger::storage {

/**
 * @brief Decoded 8.3 FAT32 directory entry (zero-allocation fixed storage).
 */
struct Fat32DirEntry {
    char name[13]{};          ///< NUL-terminated 8.3 name, e.g. "ROCK8BT.STY".
    uint32_t first_cluster = 0u;
    uint32_t file_size = 0u;
    uint8_t attributes = 0u;
    bool is_directory = false;
};

/**
 * @brief Lightweight, zero-allocation FAT32 filesystem driver over SdCardSpi.
 *
 * Supports MBR and superfloppy FAT32 volumes, directory enumeration, path lookup,
 * sequential file reading, and 8.3 file creation/overwriting (for .sty/.mid/.syx).
 * Uses a single internal 512-byte sector scratch buffer.
 */
class Fat32Volume {
public:
    static constexpr uint8_t kAttrReadOnly = 0x01u;
    static constexpr uint8_t kAttrHidden = 0x02u;
    static constexpr uint8_t kAttrSystem = 0x04u;
    static constexpr uint8_t kAttrVolumeId = 0x08u;
    static constexpr uint8_t kAttrDirectory = 0x10u;
    static constexpr uint8_t kAttrArchive = 0x20u;
    static constexpr uint8_t kAttrLfn = 0x0Fu;

    static constexpr uint32_t kFatMask = 0x0FFF'FFFFu;
    static constexpr uint32_t kEocThreshold = 0x0FFF'FFF8u;
    static constexpr uint32_t kEocValue = 0x0FFF'FFFFu;

    /**
     * @brief Case-insensitive extension check (e.g. has_extension("SONG.STY", "STY")).
     */
    static bool has_extension(const char* filename, const char* ext) noexcept {
        if (filename == nullptr || ext == nullptr) {
            return false;
        }
        const char* dot = nullptr;
        for (const char* p = filename; *p != '\0'; ++p) {
            if (*p == '.') {
                dot = p;
            }
        }
        if (dot == nullptr) {
            return false;
        }
        const char* a = dot + 1;
        const char* b = ext;
        while (*a != '\0' && *b != '\0') {
            if (to_upper(*a) != to_upper(*b)) {
                return false;
            }
            ++a;
            ++b;
        }
        return (*a == '\0' && *b == '\0');
    }

    /**
     * @brief Mounts a FAT32 volume from an initialized SdCardSpi device.
     */
    bool mount(SdCardSpi& sd) noexcept {
        unmount();
        if (!sd.is_initialized()) {
            return false;
        }

        if (sd.read_sector(0u, sector_buf_.data()) != SdResult::Ok) {
            return false;
        }
        if (sector_buf_[510] != 0x55u || sector_buf_[511] != 0xAAu) {
            return false;
        }

        uint32_t part_lba = 0u;
        if (!looks_like_fat32_bpb(sector_buf_.data())) {
            bool found_partition = false;
            for (std::size_t p = 0; p < 4u; ++p) {
                const std::size_t off = 446u + p * 16u;
                const uint8_t ptype = sector_buf_[off + 4u];
                if (ptype == 0x0Bu || ptype == 0x0Cu) {
                    part_lba = read_le32(&sector_buf_[off + 8u]);
                    if (part_lba > 0u) {
                        found_partition = true;
                        break;
                    }
                }
            }
            if (!found_partition) {
                return false;
            }
            if (sd.read_sector(part_lba, sector_buf_.data()) != SdResult::Ok) {
                return false;
            }
            if (sector_buf_[510] != 0x55u || sector_buf_[511] != 0xAAu ||
                !looks_like_fat32_bpb(sector_buf_.data())) {
                return false;
            }
        }

        const uint16_t reserved = read_le16(&sector_buf_[14]);
        const uint8_t num_fats = sector_buf_[16];
        const uint8_t spc = sector_buf_[13];
        const uint32_t spf32 = read_le32(&sector_buf_[36]);
        const uint32_t root_cl = read_le32(&sector_buf_[44]) & kFatMask;
        uint32_t total_sec = read_le32(&sector_buf_[32]);
        if (total_sec == 0u) {
            total_sec = read_le16(&sector_buf_[19]);
        }

        const uint32_t data_offset_sec =
            static_cast<uint32_t>(reserved) + (static_cast<uint32_t>(num_fats) * spf32);
        if (total_sec <= data_offset_sec || spc == 0u) {
            return false;
        }

        sd_ = &sd;
        partition_lba_ = part_lba;
        sectors_per_cluster_ = spc;
        num_fats_ = num_fats;
        sectors_per_fat_ = spf32;
        fat_start_lba_ = part_lba + static_cast<uint32_t>(reserved);
        data_start_lba_ = part_lba + data_offset_sec;
        root_cluster_ = root_cl;
        total_clusters_ = (total_sec - data_offset_sec) / static_cast<uint32_t>(spc);
        mounted_ = (total_clusters_ > 0u);
        return mounted_;
    }

    void unmount() noexcept {
        sd_ = nullptr;
        mounted_ = false;
        partition_lba_ = 0u;
        fat_start_lba_ = 0u;
        data_start_lba_ = 0u;
        sectors_per_fat_ = 0u;
        root_cluster_ = 2u;
        total_clusters_ = 0u;
        sectors_per_cluster_ = 0u;
        num_fats_ = 0u;
    }

    bool is_mounted() const noexcept { return mounted_ && sd_ != nullptr; }
    uint32_t root_cluster() const noexcept { return root_cluster_; }
    uint32_t sectors_per_cluster() const noexcept { return sectors_per_cluster_; }
    uint32_t total_clusters() const noexcept { return total_clusters_; }

    /**
     * @brief Enumerates entries in a directory cluster chain.
     * @param on_entry Callable `bool(const Fat32DirEntry&)` (return false to stop early).
     */
    template <typename Callback>
    bool list_directory(uint32_t dir_cluster, Callback&& on_entry) noexcept {
        if (!is_mounted() || dir_cluster < 2u) {
            return false;
        }

        uint32_t cluster = dir_cluster;
        uint32_t guard = 0u;
        while (cluster >= 2u && cluster < kEocThreshold && guard < total_clusters_) {
            ++guard;
            const uint32_t base_lba = cluster_to_lba(cluster);
            for (uint32_t s = 0u; s < sectors_per_cluster_; ++s) {
                if (sd_->read_sector(base_lba + s, sector_buf_.data()) != SdResult::Ok) {
                    return false;
                }
                for (std::size_t off = 0u; off < 512u; off += 32u) {
                    const uint8_t first = sector_buf_[off];
                    if (first == 0x00u) {
                        return true; // End of directory
                    }
                    if (first == 0xE5u) {
                        continue; // Deleted entry
                    }
                    const uint8_t attr = sector_buf_[off + 11u];
                    if (attr == kAttrLfn || (attr & kAttrVolumeId) != 0u) {
                        continue;
                    }

                    Fat32DirEntry entry{};
                    decode_83_name(&sector_buf_[off], entry.name);
                    entry.attributes = attr;
                    entry.is_directory = (attr & kAttrDirectory) != 0u;
                    entry.first_cluster =
                        (static_cast<uint32_t>(read_le16(&sector_buf_[off + 20u])) << 16u) |
                        static_cast<uint32_t>(read_le16(&sector_buf_[off + 26u]));
                    entry.file_size = read_le32(&sector_buf_[off + 28u]);

                    if (!on_entry(entry)) {
                        return true;
                    }
                }
            }

            uint32_t next_cl = 0u;
            if (!read_fat_entry(cluster, next_cl)) {
                return false;
            }
            cluster = next_cl;
        }
        return true;
    }

    template <typename Callback>
    bool list_root(Callback&& on_entry) noexcept {
        return list_directory(root_cluster_, static_cast<Callback&&>(on_entry));
    }

    /**
     * @brief Looks up a file or directory by 8.3 path (e.g. "ROCK.STY" or "/STYLES/ROCK.STY").
     */
    bool find_file(const char* path, Fat32DirEntry& out_entry) noexcept {
        if (!is_mounted() || path == nullptr || path[0] == '\0') {
            return false;
        }

        const char* p = path;
        while (*p == '/') {
            ++p;
        }
        if (*p == '\0') {
            return false;
        }

        uint32_t current_dir = root_cluster_;
        char segment[13]{};

        while (*p != '\0') {
            std::size_t seg_len = 0u;
            while (*p != '\0' && *p != '/') {
                if (seg_len < 12u) {
                    segment[seg_len++] = *p;
                }
                ++p;
            }
            segment[seg_len] = '\0';
            while (*p == '/') {
                ++p;
            }
            const bool is_last = (*p == '\0');

            bool found = false;
            Fat32DirEntry match{};
            const bool ok = list_directory(current_dir, [&](const Fat32DirEntry& e) noexcept -> bool {
                if (equals_ci(e.name, segment)) {
                    match = e;
                    found = true;
                    return false; // Stop scanning
                }
                return true;
            });
            if (!ok || !found) {
                return false;
            }

            if (is_last) {
                out_entry = match;
                return true;
            }
            if (!match.is_directory || match.first_cluster < 2u) {
                return false;
            }
            current_dir = match.first_cluster;
        }
        return false;
    }

    /**
     * @brief Reads up to @p max_bytes of @p entry into @p out_buf.
     */
    bool read_file(
        const Fat32DirEntry& entry,
        uint8_t* out_buf,
        std::size_t max_bytes,
        std::size_t& out_bytes_read) noexcept {
        out_bytes_read = 0u;
        if (!is_mounted() || entry.is_directory || (out_buf == nullptr && max_bytes > 0u)) {
            return false;
        }
        if (entry.file_size == 0u || max_bytes == 0u) {
            return true;
        }
        if (entry.first_cluster < 2u) {
            return false;
        }

        const std::size_t target =
            (static_cast<std::size_t>(entry.file_size) < max_bytes)
                ? static_cast<std::size_t>(entry.file_size)
                : max_bytes;

        uint32_t cluster = entry.first_cluster;
        uint32_t guard = 0u;
        while (out_bytes_read < target && cluster >= 2u && cluster < kEocThreshold &&
               guard < total_clusters_) {
            ++guard;
            const uint32_t base_lba = cluster_to_lba(cluster);
            for (uint32_t s = 0u; s < sectors_per_cluster_ && out_bytes_read < target; ++s) {
                if (sd_->read_sector(base_lba + s, sector_buf_.data()) != SdResult::Ok) {
                    return false;
                }
                const std::size_t rem = target - out_bytes_read;
                const std::size_t chunk = (rem < 512u) ? rem : 512u;
                for (std::size_t i = 0u; i < chunk; ++i) {
                    out_buf[out_bytes_read + i] = sector_buf_[i];
                }
                out_bytes_read += chunk;
            }
            if (out_bytes_read < target) {
                uint32_t next_cl = 0u;
                if (!read_fat_entry(cluster, next_cl)) {
                    return false;
                }
                cluster = next_cl;
            }
        }
        return out_bytes_read == target;
    }

    /**
     * @brief Creates or overwrites an 8.3 file inside @p dir_cluster with @p data.
     */
    bool write_file(
        uint32_t dir_cluster,
        const char* filename_83,
        const uint8_t* data,
        std::size_t length) noexcept {
        if (!is_mounted() || dir_cluster < 2u || filename_83 == nullptr ||
            (data == nullptr && length > 0u)) {
            return false;
        }

        std::array<uint8_t, 11> raw_name{};
        if (!encode_83_name(filename_83, raw_name)) {
            return false;
        }

        // 1. Locate existing entry or first reusable/free directory slot.
        bool found_existing = false;
        uint32_t slot_lba = 0u;
        std::size_t slot_off = 0u;
        bool has_slot = false;
        uint32_t old_first_cluster = 0u;

        uint32_t cluster = dir_cluster;
        uint32_t guard = 0u;
        bool end_reached = false;
        while (!found_existing && !end_reached && cluster >= 2u && cluster < kEocThreshold &&
               guard < total_clusters_) {
            ++guard;
            const uint32_t base_lba = cluster_to_lba(cluster);
            for (uint32_t s = 0u; s < sectors_per_cluster_ && !found_existing && !end_reached; ++s) {
                const uint32_t lba = base_lba + s;
                if (sd_->read_sector(lba, sector_buf_.data()) != SdResult::Ok) {
                    return false;
                }
                for (std::size_t off = 0u; off < 512u; off += 32u) {
                    const uint8_t first = sector_buf_[off];
                    if (first == 0x00u) {
                        if (!has_slot) {
                            slot_lba = lba;
                            slot_off = off;
                            has_slot = true;
                        }
                        end_reached = true;
                        break;
                    }
                    if (first == 0xE5u) {
                        if (!has_slot) {
                            slot_lba = lba;
                            slot_off = off;
                            has_slot = true;
                        }
                        continue;
                    }
                    const uint8_t attr = sector_buf_[off + 11u];
                    if (attr == kAttrLfn || (attr & kAttrVolumeId) != 0u) {
                        continue;
                    }
                    if (matches_raw_83(&sector_buf_[off], raw_name)) {
                        if ((attr & kAttrDirectory) != 0u) {
                            return false; // Refuse to overwrite a directory
                        }
                        found_existing = true;
                        has_slot = true;
                        slot_lba = lba;
                        slot_off = off;
                        old_first_cluster =
                            (static_cast<uint32_t>(read_le16(&sector_buf_[off + 20u])) << 16u) |
                            static_cast<uint32_t>(read_le16(&sector_buf_[off + 26u]));
                        break;
                    }
                }
            }
            if (!found_existing && !end_reached) {
                uint32_t next_cl = 0u;
                if (!read_fat_entry(cluster, next_cl)) {
                    return false;
                }
                cluster = next_cl;
            }
        }

        if (!has_slot) {
            return false; // Directory full (cluster expansion not yet implemented)
        }

        // 2. Free old cluster chain if overwriting an existing file.
        if (found_existing && old_first_cluster >= 2u) {
            if (!free_cluster_chain(old_first_cluster)) {
                return false;
            }
        }

        // 3. Allocate new cluster chain and stream data sectors.
        uint32_t first_cluster = 0u;
        uint32_t prev_cluster = 0u;
        std::size_t written = 0u;
        const std::size_t cluster_bytes = static_cast<std::size_t>(sectors_per_cluster_) * 512u;
        const std::size_t needed_clusters =
            (length == 0u) ? 0u : ((length + cluster_bytes - 1u) / cluster_bytes);

        for (std::size_t c = 0u; c < needed_clusters; ++c) {
            uint32_t new_cl = 0u;
            if (!find_free_cluster((prev_cluster >= 2u) ? (prev_cluster + 1u) : 2u, new_cl)) {
                if (first_cluster >= 2u) {
                    (void)free_cluster_chain(first_cluster);
                }
                return false;
            }
            if (!write_fat_entry(new_cl, kEocValue)) {
                return false;
            }
            if (prev_cluster >= 2u) {
                if (!write_fat_entry(prev_cluster, new_cl)) {
                    return false;
                }
            } else {
                first_cluster = new_cl;
            }
            prev_cluster = new_cl;

            const uint32_t base_lba = cluster_to_lba(new_cl);
            for (uint32_t s = 0u; s < sectors_per_cluster_; ++s) {
                sector_buf_.fill(0x00u);
                if (written < length) {
                    const std::size_t rem = length - written;
                    const std::size_t chunk = (rem < 512u) ? rem : 512u;
                    for (std::size_t i = 0u; i < chunk; ++i) {
                        sector_buf_[i] = data[written + i];
                    }
                    written += chunk;
                }
                if (sd_->write_sector(base_lba + s, sector_buf_.data()) != SdResult::Ok) {
                    return false;
                }
            }
        }

        // 4. Write directory entry in slot_lba at slot_off.
        if (sd_->read_sector(slot_lba, sector_buf_.data()) != SdResult::Ok) {
            return false;
        }
        uint8_t* ent = &sector_buf_[slot_off];
        for (std::size_t i = 0u; i < 32u; ++i) {
            ent[i] = 0u;
        }
        for (std::size_t i = 0u; i < 11u; ++i) {
            ent[i] = raw_name[i];
        }
        ent[11] = kAttrArchive;
        write_le16(&ent[20], static_cast<uint16_t>((first_cluster >> 16u) & 0xFFFFu));
        write_le16(&ent[26], static_cast<uint16_t>(first_cluster & 0xFFFFu));
        write_le32(&ent[28], static_cast<uint32_t>(length));

        if (sd_->write_sector(slot_lba, sector_buf_.data()) != SdResult::Ok) {
            return false;
        }
        return sd_->sync() == SdResult::Ok;
    }

private:
    static constexpr uint16_t read_le16(const uint8_t* p) noexcept {
        return static_cast<uint16_t>(
            static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8u));
    }

    static constexpr uint32_t read_le32(const uint8_t* p) noexcept {
        return static_cast<uint32_t>(p[0]) |
               (static_cast<uint32_t>(p[1]) << 8u) |
               (static_cast<uint32_t>(p[2]) << 16u) |
               (static_cast<uint32_t>(p[3]) << 24u);
    }

    static void write_le16(uint8_t* p, uint16_t v) noexcept {
        p[0] = static_cast<uint8_t>(v & 0xFFu);
        p[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
    }

    static void write_le32(uint8_t* p, uint32_t v) noexcept {
        p[0] = static_cast<uint8_t>(v & 0xFFu);
        p[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
        p[2] = static_cast<uint8_t>((v >> 16u) & 0xFFu);
        p[3] = static_cast<uint8_t>((v >> 24u) & 0xFFu);
    }

    static constexpr char to_upper(char c) noexcept {
        return (c >= 'a' && c <= 'z') ? static_cast<char>(c - ('a' - 'A')) : c;
    }

    static bool equals_ci(const char* a, const char* b) noexcept {
        while (*a != '\0' && *b != '\0') {
            if (to_upper(*a) != to_upper(*b)) {
                return false;
            }
            ++a;
            ++b;
        }
        return (*a == '\0' && *b == '\0');
    }

    static bool looks_like_fat32_bpb(const uint8_t* bpb) noexcept {
        const uint16_t bps = read_le16(&bpb[11]);
        const uint8_t spc = bpb[13];
        const uint16_t reserved = read_le16(&bpb[14]);
        const uint8_t num_fats = bpb[16];
        const uint16_t root_entries = read_le16(&bpb[17]);
        const uint16_t spf16 = read_le16(&bpb[22]);
        const uint32_t spf32 = read_le32(&bpb[36]);
        const uint32_t root_cl = read_le32(&bpb[44]) & kFatMask;

        const bool spc_pow2 = (spc != 0u) && ((spc & static_cast<uint8_t>(spc - 1u)) == 0u);
        return (bps == 512u) && spc_pow2 && (reserved > 0u) && (num_fats >= 1u) &&
               (root_entries == 0u) && (spf16 == 0u) && (spf32 > 0u) && (root_cl >= 2u);
    }

    static void decode_83_name(const uint8_t* raw, char (&out)[13]) noexcept {
        std::size_t base_end = 8u;
        while (base_end > 0u && raw[base_end - 1u] == ' ') {
            --base_end;
        }
        std::size_t ext_end = 3u;
        while (ext_end > 0u && raw[8u + ext_end - 1u] == ' ') {
            --ext_end;
        }
        std::size_t pos = 0u;
        for (std::size_t i = 0u; i < base_end; ++i) {
            out[pos++] = static_cast<char>(raw[i]);
        }
        if (ext_end > 0u) {
            out[pos++] = '.';
            for (std::size_t i = 0u; i < ext_end; ++i) {
                out[pos++] = static_cast<char>(raw[8u + i]);
            }
        }
        out[pos] = '\0';
    }

    static bool encode_83_name(const char* name, std::array<uint8_t, 11>& out) noexcept {
        out.fill(static_cast<uint8_t>(' '));
        std::size_t base_len = 0u;
        std::size_t ext_len = 0u;
        bool in_ext = false;

        for (const char* p = name; *p != '\0'; ++p) {
            const char c = *p;
            if (c == '.') {
                if (in_ext || base_len == 0u) {
                    return false;
                }
                in_ext = true;
                continue;
            }
            if (c == '/' || c == '\\' || c == ' ') {
                return false;
            }
            const uint8_t up = static_cast<uint8_t>(to_upper(c));
            if (!in_ext) {
                if (base_len >= 8u) {
                    return false;
                }
                out[base_len++] = up;
            } else {
                if (ext_len >= 3u) {
                    return false;
                }
                out[8u + ext_len++] = up;
            }
        }
        return base_len > 0u;
    }

    static bool matches_raw_83(const uint8_t* raw_entry, const std::array<uint8_t, 11>& target) noexcept {
        for (std::size_t i = 0u; i < 11u; ++i) {
            if (raw_entry[i] != target[i]) {
                return false;
            }
        }
        return true;
    }

    uint32_t cluster_to_lba(uint32_t cluster) const noexcept {
        return data_start_lba_ + ((cluster - 2u) * static_cast<uint32_t>(sectors_per_cluster_));
    }

    bool read_fat_entry(uint32_t cluster, uint32_t& out_next) noexcept {
        const uint32_t fat_offset = cluster * 4u;
        const uint32_t fat_sec = fat_start_lba_ + (fat_offset / 512u);
        const std::size_t ent_off = static_cast<std::size_t>(fat_offset % 512u);
        if (sd_->read_sector(fat_sec, sector_buf_.data()) != SdResult::Ok) {
            return false;
        }
        out_next = read_le32(&sector_buf_[ent_off]) & kFatMask;
        return true;
    }

    bool write_fat_entry(uint32_t cluster, uint32_t value) noexcept {
        const uint32_t fat_offset = cluster * 4u;
        const uint32_t sec_in_fat = fat_offset / 512u;
        const std::size_t ent_off = static_cast<std::size_t>(fat_offset % 512u);

        for (uint8_t fat_idx = 0u; fat_idx < num_fats_; ++fat_idx) {
            const uint32_t lba = fat_start_lba_ + (static_cast<uint32_t>(fat_idx) * sectors_per_fat_) + sec_in_fat;
            if (sd_->read_sector(lba, sector_buf_.data()) != SdResult::Ok) {
                return false;
            }
            const uint32_t old_val = read_le32(&sector_buf_[ent_off]);
            const uint32_t merged = (old_val & 0xF000'0000u) | (value & kFatMask);
            write_le32(&sector_buf_[ent_off], merged);
            if (sd_->write_sector(lba, sector_buf_.data()) != SdResult::Ok) {
                return false;
            }
        }
        return true;
    }

    bool find_free_cluster(uint32_t start_hint, uint32_t& out_cluster) noexcept {
        const uint32_t max_cluster = 2u + total_clusters_;
        uint32_t cl = (start_hint >= 2u && start_hint < max_cluster) ? start_hint : 2u;
        for (uint32_t checked = 0u; checked < total_clusters_; ++checked) {
            uint32_t val = 0u;
            if (!read_fat_entry(cl, val)) {
                return false;
            }
            if (val == 0u) {
                out_cluster = cl;
                return true;
            }
            ++cl;
            if (cl >= max_cluster) {
                cl = 2u;
            }
        }
        return false;
    }

    bool free_cluster_chain(uint32_t start_cluster) noexcept {
        uint32_t cl = start_cluster;
        uint32_t guard = 0u;
        while (cl >= 2u && cl < kEocThreshold && guard < total_clusters_) {
            ++guard;
            uint32_t next_cl = 0u;
            if (!read_fat_entry(cl, next_cl)) {
                return false;
            }
            if (!write_fat_entry(cl, 0u)) {
                return false;
            }
            cl = next_cl;
        }
        return true;
    }

    SdCardSpi* sd_ = nullptr;
    bool mounted_ = false;
    uint32_t partition_lba_ = 0u;
    uint32_t fat_start_lba_ = 0u;
    uint32_t data_start_lba_ = 0u;
    uint32_t sectors_per_fat_ = 0u;
    uint32_t root_cluster_ = 2u;
    uint32_t total_clusters_ = 0u;
    uint8_t sectors_per_cluster_ = 0u;
    uint8_t num_fats_ = 0u;
    std::array<uint8_t, 512> sector_buf_{};
};

} // namespace arranger::storage
