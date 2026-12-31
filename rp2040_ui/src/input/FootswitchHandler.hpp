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
 * @brief Direct GND-referenced footswitch reader (FS1-FS4) with debounce,
 *        paired chord detection (60 ms window), and long-hold recognition (600 ms).
 *
 * Gesture semantics (1 ms tick cadence):
 * - Input @p raw_mask to poll_1ms() is a 4-bit active-HIGH bitmask (bit 0 = FS1 .. bit 3 = FS4).
 * - Each switch is independently debounced over @c debounce_ticks_ consecutive identical samples.
 * - Any additional switch pressed within @c chord_window_ms_ of the first debounced press
 *   merges into the active gesture bitmask (paired/multi-footswitch chord).
 * - Releasing all switches before @c hold_threshold_ms_ emits a short-press event
 *   (@c long_hold == false) with the full captured gesture bitmask.
 * - Holding all switches of the captured gesture continuously until @c hold_threshold_ms_
 *   emits a long-hold event (@c long_hold == true) immediately and suppresses any duplicate
 *   short-press event upon subsequent release.
 */
class FootswitchHandler {
public:
    using Ui = config::BoardConfig::UiBoard;

    static constexpr std::size_t kCount = Ui::kFootswitchCount;
    static constexpr uint8_t kValidMask = static_cast<uint8_t>((1u << kCount) - 1u);
    static constexpr std::size_t kEventQueueCapacity = 8u;

    /**
     * @brief Configures GP7-GP10 as active-LOW inputs with pull-ups and resets state.
     */
    void init() noexcept {
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        for (const uint8_t pin : Ui::kFootswitchPins) {
            gpio_init(pin);
            gpio_set_dir(pin, GPIO_IN);
            // External 10 kOhm pull-ups are fitted on PCB; internal pull-up also aids
            // bench testing without external resistors.
            gpio_pull_up(pin);
        }
#endif
        reset();
    }

    /**
     * @brief Resets debounce counters, gesture state machine, and pending event queue.
     */
    void reset() noexcept {
        stable_mask_ = 0u;
        debounce_counters_.fill(0u);
        state_ = State::Idle;
        gesture_mask_ = 0u;
        elapsed_ms_ = 0u;
        queue_head_ = 0u;
        queue_tail_ = 0u;
        queue_count_ = 0u;
        queue_overflowed_ = false;
    }

    /**
     * @brief Overrides timing thresholds (defaults come from BoardConfig::UiBoard).
     */
    void configure(uint8_t debounce_ticks, uint16_t chord_window_ms, uint16_t hold_threshold_ms) noexcept {
        debounce_ticks_ = (debounce_ticks > 0u) ? debounce_ticks : 1u;
        chord_window_ms_ = chord_window_ms;
        hold_threshold_ms_ = hold_threshold_ms;
    }

    /**
     * @brief Reads GP7-GP10 (active LOW) and returns a 4-bit active-HIGH bitmask.
     */
    uint8_t read_raw_mask() const noexcept {
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        const uint32_t pins = gpio_get_all();
        uint8_t mask = 0u;
        for (std::size_t i = 0; i < kCount; ++i) {
            const bool active = ((pins >> Ui::kFootswitchPins[i]) & 1u) == 0u;
            if (active) {
                mask = static_cast<uint8_t>(mask | static_cast<uint8_t>(1u << i));
            }
        }
        return mask;
#else
        return 0u;
#endif
    }

    /**
     * @brief Samples hardware footswitch GPIOs and advances the 1 ms state machine.
     */
    void poll_1ms() noexcept {
        poll_1ms(read_raw_mask());
    }

    /**
     * @brief Advances debouncing and chord/hold state machine by 1 ms.
     * @param raw_mask 4-bit active-HIGH raw switch state (bit 0 = FS1 .. bit 3 = FS4).
     */
    void poll_1ms(uint8_t raw_mask) noexcept {
        const uint8_t masked_raw = static_cast<uint8_t>(raw_mask & kValidMask);

        // 1. Per-channel software debouncing
        for (std::size_t i = 0; i < kCount; ++i) {
            const uint8_t bit = static_cast<uint8_t>(1u << i);
            const bool raw_pressed = (masked_raw & bit) != 0u;
            const bool stable_pressed = (stable_mask_ & bit) != 0u;

            if (raw_pressed != stable_pressed) {
                ++debounce_counters_[i];
                if (debounce_counters_[i] >= debounce_ticks_) {
                    stable_mask_ = static_cast<uint8_t>(stable_mask_ ^ bit);
                    debounce_counters_[i] = 0u;
                }
            } else {
                debounce_counters_[i] = 0u;
            }
        }

        // 2. Chord window & long-hold gesture state machine
        switch (state_) {
            case State::Idle:
                if (stable_mask_ != 0u) {
                    gesture_mask_ = stable_mask_;
                    elapsed_ms_ = 0u;
                    if (chord_window_ms_ == 0u) {
                        if (hold_threshold_ms_ == 0u) {
                            push_event(gesture_mask_, true);
                            state_ = State::WaitRelease;
                        } else {
                            state_ = State::Holding;
                        }
                    } else {
                        state_ = State::ChordWindow;
                    }
                }
                break;

            case State::ChordWindow:
                if (stable_mask_ == 0u) {
                    push_event(gesture_mask_, false);
                    gesture_mask_ = 0u;
                    elapsed_ms_ = 0u;
                    state_ = State::Idle;
                } else {
                    if (elapsed_ms_ < 0xFFFFu) {
                        ++elapsed_ms_;
                    }
                    gesture_mask_ = static_cast<uint8_t>(gesture_mask_ | stable_mask_);
                    if (elapsed_ms_ >= chord_window_ms_) {
                        const bool all_gesture_held =
                            (stable_mask_ & gesture_mask_) == gesture_mask_;
                        if (all_gesture_held && (elapsed_ms_ >= hold_threshold_ms_)) {
                            push_event(gesture_mask_, true);
                            state_ = State::WaitRelease;
                        } else {
                            state_ = State::Holding;
                        }
                    }
                }
                break;

            case State::Holding:
                if (stable_mask_ == 0u) {
                    push_event(gesture_mask_, false);
                    gesture_mask_ = 0u;
                    elapsed_ms_ = 0u;
                    state_ = State::Idle;
                } else {
                    if (elapsed_ms_ < 0xFFFFu) {
                        ++elapsed_ms_;
                    }
                    const bool all_gesture_held =
                        (stable_mask_ & gesture_mask_) == gesture_mask_;
                    if (all_gesture_held && (elapsed_ms_ >= hold_threshold_ms_)) {
                        push_event(gesture_mask_, true);
                        state_ = State::WaitRelease;
                    }
                }
                break;

            case State::WaitRelease:
                if (stable_mask_ == 0u) {
                    gesture_mask_ = 0u;
                    elapsed_ms_ = 0u;
                    state_ = State::Idle;
                }
                break;
        }
    }

    /**
     * @brief Pops the oldest recognized footswitch event from the FIFO queue.
     * @param[out] out_switch_mask 4-bit active-HIGH mask of the single or chorded switches.
     * @param[out] out_long_hold True if triggered by holding >= hold_threshold_ms_.
     * @return True if an event was available, false if the queue was empty.
     */
    bool pop_event(uint8_t& out_switch_mask, bool& out_long_hold) noexcept {
        if (queue_count_ == 0u) {
            return false;
        }
        const Event& ev = event_queue_[queue_tail_];
        out_switch_mask = ev.switch_mask;
        out_long_hold = ev.long_hold;
        queue_tail_ = (queue_tail_ + 1u) % kEventQueueCapacity;
        --queue_count_;
        return true;
    }

    /** @brief Returns the current debounced 4-bit active-HIGH footswitch bitmask. */
    uint8_t stable_mask() const noexcept { return stable_mask_; }

    /** @brief Returns the number of queued unread footswitch events. */
    std::size_t pending_event_count() const noexcept { return queue_count_; }

    /** @brief Returns true if an event had to be dropped because the queue was full. */
    bool queue_overflowed() const noexcept { return queue_overflowed_; }

private:
    enum class State : uint8_t {
        Idle = 0,
        ChordWindow = 1,
        Holding = 2,
        WaitRelease = 3
    };

    struct Event {
        uint8_t switch_mask = 0u;
        bool long_hold = false;
    };

    void push_event(uint8_t switch_mask, bool long_hold) noexcept {
        if (queue_count_ >= kEventQueueCapacity) {
            queue_overflowed_ = true;
            return;
        }
        event_queue_[queue_head_] = Event{switch_mask, long_hold};
        queue_head_ = (queue_head_ + 1u) % kEventQueueCapacity;
        ++queue_count_;
    }

    uint8_t debounce_ticks_ = Ui::kDebounceTicks;
    uint16_t chord_window_ms_ = Ui::kChordWindowMs;
    uint16_t hold_threshold_ms_ = Ui::kHoldThresholdMs;

    uint8_t stable_mask_ = 0u;
    std::array<uint8_t, kCount> debounce_counters_{};

    State state_ = State::Idle;
    uint8_t gesture_mask_ = 0u;
    uint16_t elapsed_ms_ = 0u;

    std::array<Event, kEventQueueCapacity> event_queue_{};
    std::size_t queue_head_ = 0u;
    std::size_t queue_tail_ = 0u;
    std::size_t queue_count_ = 0u;
    bool queue_overflowed_ = false;
};

} // namespace arranger::ui
