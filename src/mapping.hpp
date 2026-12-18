#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <type_traits>

constexpr int kMaxCores = 64;  // per-core load beyond this many cores is ignored

// One sample of what we listen to. All values 0..1.
struct Metrics {
    float cpu = 0;  // whole-machine CPU load
    float mem = 0;  // fraction of time some task stalled on memory (PSI "some")
    float tree_cpu = 0;  // followed process tree's share of the whole machine's CPU
    float tree_mem = 0;  // followed process tree's resident memory as a share of RAM

    // Event rates per second (not 0..1); they drive the percussion.
    float ctxt = 0, faults = 0, sectors = 0;
    float net = 0;  // network bytes/s, received + sent, over physical NICs
    float temp = std::numeric_limits<float>::quiet_NaN();  // hottest CPU sensor in degrees C; NaN = no sensor

    // Per-core load 0..1 for cores 0..ncores-1 (offline cores read 0). Live only: recordings don't store it.
    int ncores = 0;
    std::array<float, kMaxCores> cores{};
};
static_assert(std::is_trivially_copyable_v<Metrics>);  // travels through the lock-free ring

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
    std::atomic<float> net_vol{0.15f}, net_thresh{32768.f};    // network bytes/s (32 KB/s)
    std::atomic<float> chord_vol{0.12f};  // core chord: one pentatonic note per CPU core
    std::atomic<float> temp_vol{0.08f};    // warmth voice: CPU temperature
    std::atomic<float> alarm_vol{0.2f};    // over-temperature chime
    std::atomic<float> temp_alarm{85.f};   // degrees C at which the chime starts
    std::atomic<float> drum_width{0.6f};  // 0 = all drums centred; 1 = hi-hat hard right, tick hard left, rain drops spread full width
};
static_assert(std::atomic<float>::is_always_lock_free && std::atomic<int>::is_always_lock_free);

// Value 0..1 to pitch on an exponential scale, so equal steps sound like equal pitch steps.
inline double tone_hz(double base_hz, double octaves, double v) { return base_hz * std::exp2(octaves * v); }

// Value 0..1 to drone intensity 0..1; sqrt lifts small values so a little pressure is already audible.
inline double drone_level(double gain, double v) { return std::sqrt(std::clamp(v * gain, 0.0, 1.0)); }

// CPU temperature (C) to warmth 0..1: neutral at 40 C and below, full at 95 C. No sensor (NaN) = 0.
inline double warmth(double temp_c) { return temp_c > 40.0 ? std::min(1.0, (temp_c - 40.0) / 55.0) : 0.0; }

// Over-temperature alarm with hysteresis: on at `thresh`, off only once below thresh - 3 C, so a reading
// hovering at the line doesn't start and stop the chime every sample. NaN (no sensor) = off.
constexpr double kAlarmHysteresis = 3.0;
inline bool alarm_on(bool was_on, double temp_c, double thresh) {
    return temp_c >= (was_on ? thresh - kAlarmHysteresis : thresh);
}

// Left/right gains for pan 0 (left) .. 0.5 (centre) .. 1 (right). Balance law: the centre is 1/1, so a
// centred voice is exactly as loud as before panning existed, and only the far side is attenuated.
struct PanGains {
    double l, r;
};
inline PanGains pan_gains(double pan) {
    pan = std::clamp(pan, 0.0, 1.0);
    return {std::min(1.0, 2.0 * (1.0 - pan)), std::min(1.0, 2.0 * pan)};
}

// Core chord: core i plays degree i%5 of a major pentatonic scale on `root`, climbing an octave every
// 5 cores over 3 octaves. Past 15 cores notes repeat, detuned slightly so equal notes don't phase-stack.
inline double chord_hz(double root, int core) {
    static constexpr int kSemis[5] = {0, 2, 4, 7, 9};
    const int deg = core % 5, oct = (core / 5) % 3, lap = core / 15;
    return root * std::exp2(oct + kSemis[deg] / 12.0) * (1.0 + 0.003 * lap);
}

// Event rate to drum hits per second: silent up to the threshold, then +4 hits/s per doubling, capped.
// Log scale because these rates span 1e2..1e6 and loudness should follow "how many times busier".
constexpr double kMaxHitsPerSec = 25.0;
inline double hits_per_sec(double rate, double threshold) {
    if (threshold <= 0 || rate <= threshold) return 0.0;
    return std::min(kMaxHitsPerSec, 4.0 * std::log2(rate / threshold));
}
