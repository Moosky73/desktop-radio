// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <type_traits>
namespace radio {
// One producer and one consumer. Neither thread writes the other's index.
template<class T, size_t Capacity> class Queue {
    static_assert(Capacity > 1 && std::is_trivially_copyable_v<T>);
    static_assert(std::atomic<size_t>::is_always_lock_free);
    std::array<T, Capacity> data_{};
    alignas(64) std::atomic<size_t> write_{};
    alignas(64) std::atomic<size_t> read_{};
public:
    bool push(const T& value) noexcept {
        const auto w = write_.load(std::memory_order_relaxed);
        if (w - read_.load(std::memory_order_acquire) == Capacity) return false;
        data_[w % Capacity] = value;
        write_.store(w + 1, std::memory_order_release); return true;
    }
    bool pop(T& value) noexcept {
        const auto r = read_.load(std::memory_order_relaxed);
        if (r == write_.load(std::memory_order_acquire)) return false;
        value = data_[r % Capacity];
        read_.store(r + 1, std::memory_order_release); return true;
    }
    size_t size() const noexcept { return write_.load(std::memory_order_acquire) - read_.load(std::memory_order_acquire); }
    // Consumer only; concurrent producer publications after the snapshot survive.
    void discard() noexcept { read_.store(write_.load(std::memory_order_acquire), std::memory_order_release); }
};
}
