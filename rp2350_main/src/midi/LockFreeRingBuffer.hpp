#pragma once

#include <array>
#include <atomic>
#include <cstddef>

namespace arranger::midi {

/**
 * @brief Single-producer, single-consumer (SPSC) lock-free ring buffer.
 *
 * @tparam T Trivially copyable element type.
 * @tparam Capacity Maximum number of storable elements.
 */
template <typename T, std::size_t Capacity>
class LockFreeRingBuffer {
    static_assert(Capacity > 0, "LockFreeRingBuffer capacity must be non-zero");

public:
    bool push(const T& item) noexcept {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        const std::size_t next = increment(head);
        if (next == tail_.load(std::memory_order_acquire)) {
            return false;
        }
        buffer_[head] = item;
        head_.store(next, std::memory_order_release);
        return true;
    }

    bool pop(T& out_item) noexcept {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire)) {
            return false;
        }
        out_item = buffer_[tail];
        tail_.store(increment(tail), std::memory_order_release);
        return true;
    }

    bool empty() const noexcept {
        return head_.load(std::memory_order_acquire) ==
               tail_.load(std::memory_order_acquire);
    }

    void clear() noexcept {
        head_.store(0u, std::memory_order_relaxed);
        tail_.store(0u, std::memory_order_relaxed);
    }

private:
    static constexpr std::size_t kStorageSize = Capacity + 1u;

    static constexpr std::size_t increment(std::size_t index) noexcept {
        return (index + 1u >= kStorageSize) ? 0u : (index + 1u);
    }

    std::array<T, kStorageSize> buffer_{};
    std::atomic<std::size_t> head_{0u};
    std::atomic<std::size_t> tail_{0u};
};

} // namespace arranger::midi
