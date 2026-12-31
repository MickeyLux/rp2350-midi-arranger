#pragma once

#include <cstddef>
#include <cstdint>
#include "SmfParser.hpp"
#include "StyleFormat.hpp"

namespace arranger::storage {

/**
 * @brief Parses Yamaha SFF1/SFF2 (.sty) files (SMF0 + CASM/CSEG/Ctab/Ctb2 chunks)
 *        into the internal RAM/Flash StyleFormat without dynamic allocation.
 */
class YamahaStyParser {
public:
    struct ParseResult {
        bool ok = false;
        bool is_sff2 = false;
        uint16_t sections_found = 0;
        uint32_t events_imported = 0;
    };

    ParseResult parse(const uint8_t* sty_bytes, std::size_t size, StyleHeader& out_header) const noexcept;

private:
    SmfParser smf_parser_{};
};

} // namespace arranger::storage
