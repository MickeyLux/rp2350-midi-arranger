#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace arranger::midi {

/**
 * @brief Timestamped outbound MIDI event scheduled for UART transmission.
 */
struct ScheduledMidiEvent {
    uint64_t fire_at_us = 0; ///< Target hardware timestamp in microseconds.
    uint8_t status = 0;      ///< MIDI status byte (including channel nibble).
    uint8_t data1 = 0;       ///< First data byte (note/CC number).
    uint8_t data2 = 0;       ///< Second data byte (velocity/value).
    uint8_t length = 3;      ///< Number of valid bytes (1..3).
};

/**
 * @brief Static min-heap ordering humanized MIDI events by timestamp.
 *
 * @tparam Capacity Maximum number of pending events in the lookahead heap.
 */
template <std::size_t Capacity>
class DeliveryHeap {
    static_assert(Capacity > 0, "DeliveryHeap capacity must be non-zero");

public:
    bool empty() const noexcept { return size_ == 0u; }
    bool full() const noexcept { return size_ == Capacity; }
    std::size_t size() const noexcept { return size_; }
    void clear() noexcept { size_ = 0u; }
    const ScheduledMidiEvent& top() const noexcept { return heap_[0]; }

    bool push(const ScheduledMidiEvent& event) noexcept {
        if (full()) {
            return false;
        }
        const std::size_t index = size_++;
        heap_[index] = event;
        sift_up(index);
        return true;
    }

    ScheduledMidiEvent pop() noexcept {
        if (empty()) {
            return {};
        }
        ScheduledMidiEvent earliest = heap_[0];
        heap_[0] = heap_[--size_];
        if (size_ > 0u) {
            sift_down(0u);
        }
        return earliest;
    }

private:
    void sift_up(std::size_t index) noexcept {
        while (index > 0u) {
            const std::size_t parent = (index - 1u) / 2u;
            if (heap_[parent].fire_at_us <= heap_[index].fire_at_us) {
                break;
            }
            swap_entries(parent, index);
            index = parent;
        }
    }

    void sift_down(std::size_t index) noexcept {
        while (true) {
            const std::size_t left = index * 2u + 1u;
            const std::size_t right = left + 1u;
            std::size_t smallest = index;

            if (left < size_ && heap_[left].fire_at_us < heap_[smallest].fire_at_us) {
                smallest = left;
            }
            if (right < size_ && heap_[right].fire_at_us < heap_[smallest].fire_at_us) {
                smallest = right;
            }
            if (smallest == index) {
                break;
            }
            swap_entries(index, smallest);
            index = smallest;
        }
    }

    void swap_entries(std::size_t a, std::size_t b) noexcept {
        const ScheduledMidiEvent tmp = heap_[a];
        heap_[a] = heap_[b];
        heap_[b] = tmp;
    }

    std::array<ScheduledMidiEvent, Capacity> heap_{};
    std::size_t size_ = 0u;
};

} // namespace arranger::midi
