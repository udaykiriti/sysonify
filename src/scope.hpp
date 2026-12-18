#pragma once
// Audio-to-GUI tap for the visualizers, plus a small FFT for the spectrum.
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <complex>
#include <cstdint>
#include <numbers>
#include <vector>

// The audio thread writes every output sample; the GUI copies the most recent N whenever it draws.
// Each slot is an atomic float (relaxed), so a read racing a write shows a mix of old and new
// samples for one frame, which is invisible in a plot, and never a data race.
struct ScopeTap {
    static constexpr std::uint32_t kSize = 8192;  // power of two; ~170 ms at 48 kHz
    std::array<std::atomic<float>, kSize> buf{};
    std::atomic<std::uint32_t> pos{0};  // total samples written; wraps harmlessly

    void write(float x) {  // audio thread only
        const auto p = pos.load(std::memory_order_relaxed);
        buf[p & (kSize - 1)].store(x, std::memory_order_relaxed);
        pos.store(p + 1, std::memory_order_release);
    }
    // Copy the latest n (<= kSize) samples, oldest first.
    void latest(float* out, std::uint32_t n) const {
        const auto end = pos.load(std::memory_order_acquire);
        for (std::uint32_t i = 0; i < n; ++i) out[i] = buf[(end - n + i) & (kSize - 1)].load(std::memory_order_relaxed);
    }
};
static_assert(std::atomic<float>::is_always_lock_free && std::atomic<std::uint32_t>::is_always_lock_free);

// Drum triggers counted by the audio thread; the GUI flashes a light when a count changes.
struct HitCounters {
    std::atomic<std::uint32_t> hat{0}, tick{0}, kick{0};
};

// In-place iterative radix-2 FFT. n = a.size() must be a power of two.
inline void fft(std::vector<std::complex<float>>& a) {
    const std::size_t n = a.size();
    for (std::size_t i = 1, j = 0; i < n; ++i) {  // bit-reversal permutation
        std::size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (std::size_t len = 2; len <= n; len <<= 1) {
        const float ang = -2.f * std::numbers::pi_v<float> / static_cast<float>(len);
        const std::complex<float> wlen(std::cos(ang), std::sin(ang));
        for (std::size_t i = 0; i < n; i += len) {
            std::complex<float> w(1.f, 0.f);
            for (std::size_t k = 0; k < len / 2; ++k) {
                const auto u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wlen;
            }
        }
    }
}

// Magnitude spectrum in dB (0 dB = full-scale sine) of n samples (n a power of two), Hann-windowed.
// Returns n/2 bins; bin k is k * sample_rate / n Hz.
inline std::vector<float> spectrum_db(const float* x, std::size_t n) {
    std::vector<std::complex<float>> a(n);
    for (std::size_t i = 0; i < n; ++i) {
        const float w = 0.5f - 0.5f * std::cos(2.f * std::numbers::pi_v<float> * i / static_cast<float>(n - 1));
        a[i] = x[i] * w;
    }
    fft(a);
    std::vector<float> db(n / 2);
    const float norm = 4.f / static_cast<float>(n);  // Hann coherent gain 0.5, and one-sided: x2
    for (std::size_t k = 0; k < n / 2; ++k) db[k] = 20.f * std::log10(std::abs(a[k]) * norm + 1e-9f);
    return db;
}

// Map a fraction 0..1 across the plot to a frequency, log-spaced from lo to hi Hz, and back.
inline float log_freq(float frac, float lo, float hi) { return lo * std::pow(hi / lo, frac); }

// Collapse FFT bins (from spectrum_db over n samples at sample_rate) into `bands` log-spaced bands
// from lo to hi Hz, each the loudest bin inside it. A band narrower than one bin takes its nearest bin.
inline std::vector<float> band_levels(const std::vector<float>& db, float sample_rate, std::size_t n,
                                      std::size_t bands, float lo, float hi) {
    std::vector<float> out(bands, -160.f);
    if (db.empty()) return out;
    const float bin_hz = sample_rate / static_cast<float>(n);
    for (std::size_t b = 0; b < bands; ++b) {
        const float f0 = log_freq(static_cast<float>(b) / bands, lo, hi);
        const float f1 = log_freq(static_cast<float>(b + 1) / bands, lo, hi);
        auto k0 = static_cast<std::size_t>(f0 / bin_hz);
        auto k1 = static_cast<std::size_t>(f1 / bin_hz);
        k0 = std::min(k0, db.size() - 1);
        k1 = std::clamp(k1, k0, db.size() - 1);
        for (std::size_t k = k0; k <= k1; ++k) out[b] = std::max(out[b], db[k]);
    }
    return out;
}
