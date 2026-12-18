#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <optional>

// Single-producer single-consumer lock-free ring. Safe to pop from the audio thread:
// no locks, no allocation. N must be a power of two.
template <typename T, std::size_t N>
class SpscRing {
    static_assert(N >= 2 && (N & (N - 1)) == 0, "N must be a power of two");

public:
    bool push(const T& v) {  // producer thread only
        const auto w = write_.load(std::memory_order_relaxed);
        if (w - read_.load(std::memory_order_acquire) == N) return false;  // full
        buf_[w & (N - 1)] = v;
        write_.store(w + 1, std::memory_order_release);
        return true;
    }

    std::optional<T> pop() {  // consumer thread only
        const auto r = read_.load(std::memory_order_relaxed);
        if (r == write_.load(std::memory_order_acquire)) return std::nullopt;  // empty
        T v = buf_[r & (N - 1)];
        read_.store(r + 1, std::memory_order_release);
        return v;
    }

private:
    std::array<T, N> buf_{};
    // Separate cache lines so producer and consumer don't fight over one line.
    alignas(64) std::atomic<std::size_t> write_{0};
    alignas(64) std::atomic<std::size_t> read_{0};
};
