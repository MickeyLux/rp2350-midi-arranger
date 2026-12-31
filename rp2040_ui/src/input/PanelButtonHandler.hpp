#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include "config/BoardConfig.hpp"
#include "protocol/UiProtocol.hpp"

namespace arranger::ui {

/**
 * @brief Debounced panel button event emitted by PanelButtonHandler.
 */
struct PanelButtonEvent {
    uint8_t button_index = 0u;
    protocol::ButtonAction action = protocol::ButtonAction::Pressed;
    bool shift_held = false;
};

/**
 * @brief 16-channel panel button debouncer with 600 ms long-hold and ShiftMenu modifier tracking.
 *
 * Consumes the active-HIGH 16-bit button bitmask returned by ShiftRegisterBus::transfer()
 * at a 1 kHz cadence:
 * - Each button is independently debounced over @c debounce_ticks_ consecutive identical samples.
 * - Rising edge emits ButtonAction::Pressed immediately upon debounce completion.
 * - Holding a button continuously for @c hold_threshold_ms_ emits ButtonAction::LongHold once.
 * - Falling edge emits ButtonAction::Released upon debounce completion.
 * - Events on any button other than ShiftMenu carry @c shift_held == true whenever ShiftMenu
 *   is currently pressed in the debounced mask.
 */
class PanelButtonHandler {
public:
    using Ui = config::BoardConfig::UiBoard;

    static constexpr std::size_t kCount = Ui::kPanelButtonCount;
    static constexpr uint8_t kShiftButtonIndex =
        static_cast<uint8_t>(config::PanelButton::ShiftMenu);
    static constexpr std::size_t kEventQueueCapacity = 32u;

    void init() noexcept { reset(); }

    void reset() noexcept {
        stable_mask_ = 0u;
        hold_fired_mask_ = 0u;
        debounce_counters_.fill(0u);
        hold_elapsed_ms_.fill(0u);
        queue_head_ = 0u;
        queue_tail_ = 0u;
        queue_count_ = 0u;
        queue_overflowed_ = false;
    }

    /**
     * @brief Overrides default timing thresholds from BoardConfig::UiBoard.
     */
    void configure(uint8_t debounce_ticks, uint16_t hold_threshold_ms) noexcept {
        debounce_ticks_ = (debounce_ticks > 0u) ? debounce_ticks : 1u;
        hold_threshold_ms_ = (hold_threshold_ms > 0u) ? hold_threshold_ms : 1u;
    }

    /**
     * @brief Advances debouncing and press/release/hold detection by 1 ms.
     * @param raw_mask 16-bit active-HIGH raw button state from ShiftRegisterBus::transfer().
     */
    void poll_1ms(uint16_t raw_mask) noexcept {
        const uint16_t prev_stable = stable_mask_;

        // Pass 1: Debounce all 16 channels first so ShiftMenu state is settled before event emission.
        for (std::size_t i = 0; i < kCount; ++i) {
            const uint16_t bit = static_cast<uint16_t>(1u << i);
            const bool raw_pressed = (raw_mask & bit) != 0u;
            const bool stable_pressed = (stable_mask_ & bit) != 0u;

            if (raw_pressed != stable_pressed) {
                ++debounce_counters_[i];
                if (debounce_counters_[i] >= debounce_ticks_) {
                    stable_mask_ = static_cast<uint16_t>(stable_mask_ ^ bit);
                    debounce_counters_[i] = 0u;
                }
            } else {
                debounce_counters_[i] = 0u;
            }
        }

        const bool shift_active = is_shift_held();

        // Pass 2: Edge and long-hold detection per button.
        for (std::size_t i = 0; i < kCount; ++i) {
            const uint16_t bit = static_cast<uint16_t>(1u << i);
            const bool was_pressed = (prev_stable & bit) != 0u;
            const bool is_pressed_now = (stable_mask_ & bit) != 0u;
            const bool event_shift = (i != kShiftButtonIndex) && shift_active;

            if (!was_pressed && is_pressed_now) {
                hold_elapsed_ms_[i] = 0u;
                hold_fired_mask_ = static_cast<uint16_t>(hold_fired_mask_ & static_cast<uint16_t>(~bit));
                push_event(static_cast<uint8_t>(i), protocol::ButtonAction::Pressed, event_shift);
            } else if (was_pressed && is_pressed_now) {
                if (hold_elapsed_ms_[i] < 0xFFFFu) {
                    ++hold_elapsed_ms_[i];
                }
                const bool already_fired = (hold_fired_mask_ & bit) != 0u;
                if (!already_fired && (hold_elapsed_ms_[i] >= hold_threshold_ms_)) {
                    hold_fired_mask_ = static_cast<uint16_t>(hold_fired_mask_ | bit);
                    push_event(static_cast<uint8_t>(i), protocol::ButtonAction::LongHold, event_shift);
                }
            } else if (was_pressed && !is_pressed_now) {
                hold_elapsed_ms_[i] = 0u;
                hold_fired_mask_ = static_cast<uint16_t>(hold_fired_mask_ & static_cast<uint16_t>(~bit));
                push_event(static_cast<uint8_t>(i), protocol::ButtonAction::Released, event_shift);
            }
        }
    }

    /**
     * @brief Pops the oldest button event from the FIFO queue.
     */
    bool pop_event(PanelButtonEvent& out_event) noexcept {
        if (queue_count_ == 0u) {
            return false;
        }
        out_event = event_queue_[queue_tail_];
        queue_tail_ = (queue_tail_ + 1u) % kEventQueueCapacity;
        --queue_count_;
        return true;
    }

    uint16_t stable_mask() const noexcept { return stable_mask_; }

    bool is_shift_held() const noexcept {
        return ((stable_mask_ >> kShiftButtonIndex) & 1u) != 0u;
    }

    bool is_pressed(config::PanelButton button) const noexcept {
        const uint8_t idx = static_cast<uint8_t>(button);
        if (idx >= kCount) {
            return false;
        }
        return ((stable_mask_ >> idx) & 1u) != 0u;
    }

    std::size_t pending_event_count() const noexcept { return queue_count_; }
    bool queue_overflowed() const noexcept { return queue_overflowed_; }

private:
    void push_event(uint8_t button_index, protocol::ButtonAction action, bool shift_held) noexcept {
        if (queue_count_ >= kEventQueueCapacity) {
            queue_overflowed_ = true;
            return;
        }
        event_queue_[queue_head_] = PanelButtonEvent{button_index, action, shift_held};
        queue_head_ = (queue_head_ + 1u) % kEventQueueCapacity;
        ++queue_count_;
    }

    uint8_t debounce_ticks_ = Ui::kDebounceTicks;
    uint16_t hold_threshold_ms_ = Ui::kHoldThresholdMs;

    uint16_t stable_mask_ = 0u;
    uint16_t hold_fired_mask_ = 0u;
    std::array<uint8_t, kCount> debounce_counters_{};
    std::array<uint16_t, kCount> hold_elapsed_ms_{};

    std::array<PanelButtonEvent, kEventQueueCapacity> event_queue_{};
    std::size_t queue_head_ = 0u;
    std::size_t queue_tail_ = 0u;
    std::size_t queue_count_ = 0u;
    bool queue_overflowed_ = false;
};

} // namespace arranger::ui
