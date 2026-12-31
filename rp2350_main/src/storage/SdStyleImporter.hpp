#pragma once

#include <cstdint>

namespace arranger::storage {

/**
 * @brief Handles SPI1 Micro-SD mounting and safe Flash import (with Core 0 lockout).
 */
class SdStyleImporter {
public:
    bool is_card_present() const noexcept;
    bool mount() noexcept;
    void unmount() noexcept;
};

} // namespace arranger::storage
