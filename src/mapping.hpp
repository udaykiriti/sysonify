#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>

// One sample of what we listen to. All values 0..1.
struct Metrics {
    float cpu = 0;  // whole-machine CPU load
    float mem = 0;  // fraction of time some task stalled on memory (PSI "some")
    float tree_cpu = 0;  // followed process tree's share of the whole machine's CPU
    float tree_mem = 0;  // followed process tree's resident memory as a share of RAM

    // Event rates per second (not 0..1); they drive the percussion.
    float ctxt = 0, faults = 0, sectors = 0;
};

enum Source : int { kSrcCpu = 0, kSrcMem, kSrcTreeCpu, kSrcTreeMem, kSrcCount };
inline const char* const kSourceNames[kSrcCount] = {"CPU load", "Memory stall", "Followed CPU", "Followed RAM"};

inline float metric(const Metrics& m, int src) {
    switch (src) {
        case kSrcMem: return m.mem;
        case kSrcTreeCpu: return m.tree_cpu;
        case kSrcTreeMem: return m.tree_mem;
        default: return m.cpu;
    }
}

// Settings the GUI writes and the audio thread reads. Plain atomics: no locks on the audio thread.
struct Params {
    std::atomic<int> tone_src{kSrcCpu};
    std::atomic<float> tone_vol{0.2f};
    std::atomic<float> tone_base_hz{110.f};
    std::atomic<float> tone_octaves{3.f};

    std::atomic<int> drone_src{kSrcMem};
    std::atomic<float> drone_vol{0.25f};
    std::atomic<float> drone_base_hz{55.f};
    std::atomic<float> drone_gain{4.f};  // stall fractions are tiny; 4 means 25% stall = full intensity

    // Percussion: below the threshold rate a voice is silent. Defaults sit ~2x above this laptop's idle
    // *with sysonify running*: its own audio/GUI wakeups (and PipeWire's, the compositor's) add ~9k
    // context switches/s, so a lower hat threshold made an idle machine tick on its own.
    std::atomic<float> hat_vol{0.15f}, hat_thresh{20000.f};    // context switches/s
    std::atomic<float> tick_vol{0.15f}, tick_thresh{2000.f};   // page faults/s
    std::atomic<float> kick_vol{0.3f}, kick_thresh{200.f};     // disk sectors/s (200 = 100 KB/s)
    std::atomic<float> drum_width{0.6f};  // 0 = all drums centred; 1 = hi-hat hard right, tick hard left
};
static_assert(std::atomic<float>::is_always_lock_free && std::atomic<int>::is_always_lock_free);

// Value 0..1 to pitch on an exponential scale, so equal steps sound like equal pitch steps.
inline double tone_hz(double base_hz, double octaves, double v) { return base_hz * std::exp2(octaves * v); }

// Value 0..1 to drone intensity 0..1; sqrt lifts small values so a little pressure is already audible.
inline double drone_level(double gain, double v) { return std::sqrt(std::clamp(v * gain, 0.0, 1.0)); }

// Left/right gains for pan 0 (left) .. 0.5 (centre) .. 1 (right). Balance law: the centre is 1/1, so a
// centred voice is exactly as loud as before panning existed, and only the far side is attenuated.
struct PanGains {
    double l, r;
};
inline PanGains pan_gains(double pan) {
    pan = std::clamp(pan, 0.0, 1.0);
    return {std::min(1.0, 2.0 * (1.0 - pan)), std::min(1.0, 2.0 * pan)};
}

// Event rate to drum hits per second: silent up to the threshold, then +4 hits/s per doubling, capped.
// Log scale because these rates span 1e2..1e6 and loudness should follow "how many times busier".
constexpr double kMaxHitsPerSec = 25.0;
inline double hits_per_sec(double rate, double threshold) {
    if (threshold <= 0 || rate <= threshold) return 0.0;
    return std::min(kMaxHitsPerSec, 4.0 * std::log2(rate / threshold));
}
