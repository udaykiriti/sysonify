// The core chord's rotating oscillators must sound the same as the plain per-sample std::sin they replaced.
// Renders 60 s of chord-only audio through render() next to a copy of the old math, with odd block sizes,
// notes fading out and back in, and a pitch change, and checks the two never drift apart.
#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

#include "synth.hpp"

// The chord voice exactly as render() computed it before the oscillator change: one std::sin per note per sample.
struct RefChord {
    double amp[kMaxCores] = {}, phase[kMaxCores] = {};
    int n = 0;

    void render(const Params& p, const Metrics& m, double sr, float* out, std::uint32_t frames) {
        const int ncores = std::clamp(m.ncores, 0, kMaxCores);
        n = std::max(n, ncores);
        const double gain = p.chord_vol.load() / std::sqrt(std::max(1, ncores));
        const double glide = glide_coef(0.4, sr), width = p.drum_width.load(), root = p.drone_base_hz.load() * 4.0;
        for (std::uint32_t i = 0; i < frames; ++i) {
            double l = 0, r = 0;
            for (int k = 0; k < n; ++k) {
                const double load = k < ncores ? std::clamp(static_cast<double>(m.cores[k]), 0.0, 1.0) : 0.0;
                amp[k] += (gain * load * load - amp[k]) * glide;
                if (amp[k] < 1e-5) continue;
                const double c = amp[k] * std::sin(kTwoPi * phase[k]);
                const PanGains g = pan_gains(ncores > 1 ? 0.5 + width * (k / (ncores - 1.0) - 0.5) : 0.5);
                l += c * g.l;
                r += c * g.r;
                phase[k] += chord_hz(root, k) / sr;
                phase[k] -= std::floor(phase[k]);
            }
            out[2 * i] = static_cast<float>(std::tanh(l));
            out[2 * i + 1] = static_cast<float>(std::tanh(r));
        }
    }
};

int main() {
    constexpr double sr = 48000;
    Params p;
    p.tone_vol = p.drone_vol = p.hat_vol = p.tick_vol = p.kick_vol = 0.f;  // chord only
    p.chord_vol = 0.5f;
    p.drum_width = 1.f;
    Metrics m;
    m.ncores = 12;
    for (int k = 0; k < 12; ++k) m.cores[k] = 0.3f + 0.05f * k;

    Synth s(p);
    s.last = m;
    RefChord ref;
    const std::uint32_t sizes[] = {512, 1, 7, 4096, 333, 64};
    std::vector<float> got(4096 * 2), want(4096 * 2);
    double max_err = 0, last_err = 0;
    std::uint32_t done = 0;
    for (int b = 0; done < 60 * sr; ++b) {
        if (done >= 20 * sr && done < 30 * sr) {  // half the cores go idle: their notes fade below the gate
            for (int k = 0; k < 6; ++k) s.last.cores[k] = 0.f;
        } else if (done >= 30 * sr && done < 40 * sr) {  // and come back, with a new root
            s.last = m;
            p.drone_base_hz = 61.7f;
        } else if (done >= 40 * sr) {  // fixed pitch and load for the last 20 s: any drift would show here
            s.last = m;
        }
        const std::uint32_t n = sizes[b % 6];
        render(s, got.data(), n, 2);
        ref.render(p, s.last, sr, want.data(), n);
        for (std::uint32_t i = 0; i < 2 * n; ++i) {
            const double e = std::fabs(got[i] - want[i]);
            max_err = std::max(max_err, e);
            if (done >= 59 * sr) last_err = std::max(last_err, e);
        }
        done += n;
    }
    double max_phase = 0;
    for (int k = 0; k < 12; ++k) {
        const double d = std::fabs(s.chord_phase[k] - ref.phase[k]);
        max_phase = std::max(max_phase, std::min(d, 1 - d));  // phases wrap at 1
    }
    std::printf("oscillator_test: max |error| %.3g (last second %.3g), phase drift after 60 s %.3g cycles\n", max_err,
                last_err, max_phase);
    std::fflush(stdout);  // shown even if the assert fails
    assert(max_err < 1e-5 && last_err < 1e-5 && max_phase < 1e-8);

    // Glides toward silence used to decay forever into subnormal numbers, which are very slow to compute.
    Synth f(p);
    f.chord_n = kMaxCores;
    for (double& a : f.chord_amp) a = 1e-310;
    f.drone = 1e-310;
    render(f, got.data(), 16, 2);
    for (double a : f.chord_amp) assert(a == 0 || std::fpclassify(a) == FP_NORMAL);
    assert(f.drone == 0 || std::fpclassify(f.drone) == FP_NORMAL);

    std::puts("oscillator_test: ok");
}
