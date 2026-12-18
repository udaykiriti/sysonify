// How fast is render()? Renders 10 s at 48 kHz stereo in 512-frame blocks (a typical callback size) for
// an idle machine, a typical one and the worst case, and prints ns/frame and "x realtime" (median of 3).
// As a test it asserts the worst case runs well faster than real time, on optimized, unsanitized builds.
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <vector>

#include "synth.hpp"

#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(undefined_behavior_sanitizer)
#define SYSONIFY_BENCH_SANITIZED 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define SYSONIFY_BENCH_SANITIZED 1
#endif

constexpr double kSr = 48000.0;
constexpr std::uint32_t kBlock = 512, kSeconds = 10;
volatile float sink;

// Returns ns per frame, median of 3 runs.
static double bench(const char* name, const Params& p, const Metrics& m, bool faded = false) {
    double ns[3];
    for (double& run : ns) {
        Synth s(p);
        s.sample_rate = kSr;
        s.last = m;
        if (faded) {  // state minutes after a busy period: the glides have decayed into subnormal range
            s.chord_n = kMaxCores;
            std::fill(s.chord_amp, s.chord_amp + kMaxCores, 1e-310);
            s.drone = 1e-310;
            s.warmth = 1e-310;
        }
        std::vector<float> buf(kBlock * 2);
        const std::uint32_t blocks = static_cast<std::uint32_t>(kSr) * kSeconds / kBlock;
        const auto t0 = std::chrono::steady_clock::now();
        for (std::uint32_t b = 0; b < blocks; ++b) {
            render(s, buf.data(), kBlock, 2);
            sink = buf[0];  // keep the output alive
        }
        const std::chrono::duration<double, std::nano> dt = std::chrono::steady_clock::now() - t0;
        run = dt.count() / (blocks * kBlock);
    }
    std::sort(ns, ns + 3);
    const double realtime = 1e9 / kSr / ns[1];
    std::printf("%-8s %8.1f ns/frame %9.0fx realtime   (runs %.1f / %.1f / %.1f)\n", name, ns[1], realtime, ns[0],
                ns[1], ns[2]);
    std::fflush(stdout);  // shown even if the assert below fails
    return ns[1];
}

int main() {
    Params idle_p;
    bench("idle", idle_p, Metrics{});

    bench("faded", idle_p, Metrics{}, true);

    Params typ_p;  // defaults: tone, drone, drums and chord all on
    Metrics typ{0.3f, 0.05f, 0, 0, 40000, 4000, 400};
    typ.ncores = 12;
    typ.cores.fill(0.3f);
    bench("typical", typ_p, typ);

    Params worst_p;  // every volume at its slider maximum, drone fully on
    for (auto* v : {&worst_p.tone_vol, &worst_p.drone_vol, &worst_p.chord_vol, &worst_p.hat_vol, &worst_p.tick_vol,
                    &worst_p.kick_vol, &worst_p.net_vol, &worst_p.temp_vol, &worst_p.alarm_vol})
        v->store(0.5f);
    worst_p.drum_width.store(1.f);
    Metrics worst{1, 1, 1, 1, 1e7f, 1e7f, 1e7f, 1e9f, 100};  // every drum at its 25 hits/s cap, CPU hot: warmth + alarm
    worst.ncores = kMaxCores;
    worst.cores.fill(1.f);
    const double worst_ns = bench("worst", worst_p, worst);

#if defined(__OPTIMIZE__) && !defined(SYSONIFY_BENCH_SANITIZED)
    // 20x realtime: a 512-frame block (10.7 ms) renders in under 0.55 ms, leaving room for a loaded machine.
    assert(1e9 / kSr / worst_ns > 20.0);
#else
    (void)worst_ns;
    std::puts("render_bench: unoptimized or sanitized build, speed not asserted");
#endif
    std::puts("render_bench: ok");
}
