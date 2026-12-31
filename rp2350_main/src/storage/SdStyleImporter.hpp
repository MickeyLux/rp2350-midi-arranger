#pragma once

#include <cstdint>
#include "SdCardSpi.hpp"

namespace arranger::storage {

/**
 * @brief Handles SPI1 Micro-SD mounting and future safe Flash import (with Core 0 lockout).
 */
class SdStyleImporter {
public:
    void init() noexcept {
        mounted_ = false;
        sd_.init_bus();
    }

    bool is_card_present() const noexcept {
        return sd_.is_card_present();
    }

    bool mount() noexcept {
        if (!sd_.is_card_present()) {
            mounted_ = false;
            return false;
        }
        mounted_ = (sd_.initialize_card() == SdResult::Ok);
        return mounted_;
    }

    void unmount() noexcept {
        if (mounted_) {
            (void)sd_.sync();
        }
        sd_.deinitialize_card();
        mounted_ = false;
    }

    bool is_mounted() const noexcept { return mounted_ && sd_.is_initialized(); }

    SdCardSpi& sd_card() noexcept { return sd_; }
    const SdCardSpi& sd_card() const noexcept { return sd_; }

private:
    SdCardSpi sd_{};
    bool mounted_ = false;
};

} // namespace arranger::storage
