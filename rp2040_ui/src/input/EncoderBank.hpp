#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include "config/BoardConfig.hpp"

#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
#include "hardware/gpio.h"
#endif

namespace arranger::ui {

/**
 * @brief Quadrature decoder for 6x Bourns PEC11R rotary encoders directly on RP2040 GPIOs.
 *
 * Uses a 4-state Gray-code transition lookup table (4 quarter-steps per mechanical detent)
 * so single-edge contact bounce naturally cancels out without spurious detent clicks.
 */
class EncoderBank {
public:
    using Ui = config::BoardConfig::UiBoard;

    static constexpr std::size_t kCount = Ui::kEncoderCount;
    static constexpr int8_t kStepsPerDetent = 4;
    static constexpr int8_t kMaxDelta = 127;
    static constexpr int8_t kMinDelta = -127;

    /**
     * @brief Configures all 12 encoder GPIOs as inputs with pull-ups and seeds initial states.
     */
    void init() noexcept {
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        for (const auto& ep : Ui::kEncoderPins) {
            gpio_init(ep.pin_a);
            gpio_set_dir(ep.pin_a, GPIO_IN);
            gpio_pull_up(ep.pin_a);

            gpio_init(ep.pin_b);
            gpio_set_dir(ep.pin_b, GPIO_IN);
            gpio_pull_up(ep.pin_b);
        }

        const uint32_t pins = gpio_get_all();
        for (std::size_t i = 0; i < kCount; ++i) {
            const auto& ep = Ui::kEncoderPins[i];
            const uint8_t a = static_cast<uint8_t>((pins >> ep.pin_a) & 1u);
            const uint8_t b = static_cast<uint8_t>((pins >> ep.pin_b) & 1u);
            prev_state_[i] = static_cast<uint8_t>((a << 1u) | b);
            sub_step_[i] = 0;
            accum_delta_[i] = 0;
        }
#else
        reset(0x03u);
#endif
    }

    /**
     * @brief Resets all encoders to a known 2-bit AB resting state and clears pending deltas.
     * @param initial_ab 2-bit resting state ((A << 1) | B); defaults to 0b11 (pull-up HIGH).
     */
    void reset(uint8_t initial_ab = 0x03u) noexcept {
        const uint8_t masked = static_cast<uint8_t>(initial_ab & 0x03u);
        for (std::size_t i = 0; i < kCount; ++i) {
            prev_state_[i] = masked;
            sub_step_[i] = 0;
            accum_delta_[i] = 0;
        }
    }

    /**
     * @brief Resets a single encoder to a known 2-bit AB resting state and clears its delta.
     */
    void reset_encoder(std::size_t index, uint8_t initial_ab = 0x03u) noexcept {
        if (index >= kCount) {
            return;
        }
        prev_state_[index] = static_cast<uint8_t>(initial_ab & 0x03u);
        sub_step_[index] = 0;
        accum_delta_[index] = 0;
    }

    /**
     * @brief Samples all 6 encoders directly from RP2040 GPIOs in one atomic read.
     */
    void sample() noexcept {
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        const uint32_t pins = gpio_get_all();
        for (std::size_t i = 0; i < kCount; ++i) {
            const auto& ep = Ui::kEncoderPins[i];
            const uint8_t a = static_cast<uint8_t>((pins >> ep.pin_a) & 1u);
            const uint8_t b = static_cast<uint8_t>((pins >> ep.pin_b) & 1u);
            sample_raw(i, static_cast<uint8_t>((a << 1u) | b));
        }
#endif
    }

    /**
     * @brief Feeds a single 2-bit quadrature sample ((A << 1) | B) for encoder @p index.
     */
    void sample_raw(std::size_t index, uint8_t ab_state) noexcept {
        if (index >= kCount) {
            return;
        }

        const uint8_t curr = static_cast<uint8_t>(ab_state & 0x03u);
        const uint8_t transition = static_cast<uint8_t>((prev_state_[index] << 2u) | curr);
        prev_state_[index] = curr;

        const int8_t step = kTransitionTable[transition];
        if (step == 0) {
            return;
        }

        sub_step_[index] = static_cast<int8_t>(sub_step_[index] + step);

        if (sub_step_[index] >= kStepsPerDetent) {
            sub_step_[index] = static_cast<int8_t>(sub_step_[index] - kStepsPerDetent);
            if (accum_delta_[index] < kMaxDelta) {
                accum_delta_[index] = static_cast<int8_t>(accum_delta_[index] + 1);
            }
        } else if (sub_step_[index] <= -kStepsPerDetent) {
            sub_step_[index] = static_cast<int8_t>(sub_step_[index] + kStepsPerDetent);
            if (accum_delta_[index] > kMinDelta) {
                accum_delta_[index] = static_cast<int8_t>(accum_delta_[index] - 1);
            }
        }
    }

    /**
     * @brief Feeds a full array of 2-bit quadrature samples for all 6 encoders.
     */
    void sample_all(const std::array<uint8_t, kCount>& ab_states) noexcept {
        for (std::size_t i = 0; i < kCount; ++i) {
            sample_raw(i, ab_states[i]);
        }
    }

    /**
     * @brief Returns and clears the accumulated signed detent delta for encoder @p index.
     */
    int8_t consume_delta(std::size_t index) noexcept {
        if (index >= kCount) {
            return 0;
        }
        const int8_t delta = accum_delta_[index];
        accum_delta_[index] = 0;
        return delta;
    }

    /**
     * @brief Returns the currently accumulated detent delta without clearing it.
     */
    int8_t peek_delta(std::size_t index) const noexcept {
        if (index >= kCount) {
            return 0;
        }
        return accum_delta_[index];
    }

private:
    // Gray-code transition LUT indexed by ((prev_ab << 2) | curr_ab), where ab = ((A << 1) | B).
    // CW  (A leads B): 11 -> 01 -> 00 -> 10 -> 11 (+1 per edge, +4 per detent)
    // CCW (B leads A): 11 -> 10 -> 00 -> 01 -> 11 (-1 per edge, -4 per detent)
    static constexpr std::array<int8_t, 16> kTransitionTable = {
         0, -1, +1,  0,
        +1,  0,  0, -1,
        -1,  0,  0, +1,
         0, +1, -1,  0
    };

    std::array<uint8_t, kCount> prev_state_{0x03u, 0x03u, 0x03u, 0x03u, 0x03u, 0x03u};
    std::array<int8_t, kCount> sub_step_{};
    std::array<int8_t, kCount> accum_delta_{};
};

} // namespace arranger::ui
