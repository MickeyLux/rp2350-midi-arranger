#pragma once

#include <cstddef>
#include <cstdint>
#include "Fat32Volume.hpp"
#include "SdCardSpi.hpp"
#include "YamahaStyParser.hpp"

namespace arranger::storage {

/**
 * @brief Handles SPI1 Micro-SD + FAT32 mounting and file import/export for styles,
 *        SMF songs, and SysEx dumps.
 */
class SdStyleImporter {
public:
    void init() noexcept {
        mounted_ = false;
        fat32_.unmount();
        sd_.init_bus();
    }

    bool is_card_present() const noexcept {
        return sd_.is_card_present();
    }

    /**
     * @brief Initializes the SD card via SPI1 and mounts its FAT32 filesystem.
     */
    bool mount() noexcept {
        if (!sd_.is_card_present()) {
            mounted_ = false;
            return false;
        }
        if (sd_.initialize_card() != SdResult::Ok) {
            mounted_ = false;
            return false;
        }
        mounted_ = fat32_.mount(sd_);
        if (!mounted_) {
            sd_.deinitialize_card();
        }
        return mounted_;
    }

    void unmount() noexcept {
        fat32_.unmount();
        if (sd_.is_initialized()) {
            (void)sd_.sync();
            sd_.deinitialize_card();
        }
        mounted_ = false;
    }

    bool is_mounted() const noexcept {
        return mounted_ && sd_.is_initialized() && fat32_.is_mounted();
    }

    /**
     * @brief Reads a file by 8.3 path (e.g. "/STYLES/ROCK.STY") into a fixed caller buffer.
     */
    bool load_file(
        const char* path,
        uint8_t* out_buf,
        std::size_t max_bytes,
        std::size_t& out_bytes_read) noexcept {
        out_bytes_read = 0u;
        if (!is_mounted()) {
            return false;
        }
        Fat32DirEntry entry{};
        if (!fat32_.find_file(path, entry)) {
            return false;
        }
        return fat32_.read_file(entry, out_buf, max_bytes, out_bytes_read);
    }

    /**
     * @brief Writes or overwrites an 8.3 file in the root directory (e.g. SysEx/SMF export).
     */
    bool save_root_file(const char* filename_83, const uint8_t* data, std::size_t length) noexcept {
        if (!is_mounted()) {
            return false;
        }
        return fat32_.write_file(fat32_.root_cluster(), filename_83, data, length);
    }

    /**
     * @brief Loads and parses a Yamaha .sty file from SD into StyleHeader + RamMidiEvent arena.
     */
    YamahaStyParser::ParseResult import_style(
        const char* path,
        uint8_t* scratch_file_buf,
        std::size_t scratch_capacity,
        StyleHeader& out_header,
        RamMidiEvent* out_events = nullptr,
        std::size_t max_events = 0u,
        std::array<StyleSectionSlice, kStyleSectionCount>* out_slices = nullptr) noexcept {
        std::size_t file_size = 0u;
        if (!load_file(path, scratch_file_buf, scratch_capacity, file_size)) {
            return YamahaStyParser::ParseResult{};
        }
        return sty_parser_.parse(scratch_file_buf, file_size, out_header, out_events, max_events, out_slices);
    }

    SdCardSpi& sd_card() noexcept { return sd_; }
    const SdCardSpi& sd_card() const noexcept { return sd_; }
    Fat32Volume& volume() noexcept { return fat32_; }
    const Fat32Volume& volume() const noexcept { return fat32_; }

private:
    SdCardSpi sd_{};
    Fat32Volume fat32_{};
    YamahaStyParser sty_parser_{};
    bool mounted_ = false;
};

} // namespace arranger::storage
