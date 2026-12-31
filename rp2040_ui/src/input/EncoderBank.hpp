#pragma once

#include <array>
#include <cstdint>
#include "config/BoardConfig.hpp"

namespace arranger::ui {

/**
 * @brief Quadrature decoder for 6x Bourns PEC11R rotary encoders directly on RP2040 GPIOs.
 */
class EncoderBank {
public:
    static constexpr std::size_t kCount = config::BoardConfig::UiBoard::kEncoderCount;

    void init() noexcept;
    void sample() noexcept;
    int8_t consume_delta(std::size_t index) noexcept;

private:
    std::array<uint8_t, kCount> prev_state_{};
    std::array<int8_t, kCount> accum_delta_{};
};

} // namespace arranger::ui
