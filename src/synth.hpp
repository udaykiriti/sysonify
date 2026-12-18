#pragma once
// The sound engine: metrics in, audio samples out.
#include <cmath>
#include <algorithm>
#include <cstdint>
#include <numbers>

#include "mapping.hpp"
#include "scope.hpp"
#include "spsc_ring.hpp"

constexpr double kTwoPi = 2.0 * std::numbers::pi;

struct Synth {
    explicit Synth(const Params& p) : params(p) {}
    SpscRing<Metrics, 64> in;  // live mode: latest metrics from the sampler thread
    const Params& params;      // read with relaxed loads; the GUI may change them at any time
    double sample_rate = 48000.0;
    Metrics last;  // metrics being played; render() thread only
    ScopeTap* tap = nullptr;  // if set, every output frame is copied here for the visualizers
    HitCounters hits;         // drum triggers, read by the GUI

    double hz = 110.0, phase = 0.0;  // tone
    double drone = 0.0;              // drone intensity 0..1, smoothed
    double drone_phase[3] = {0, 0, 0};
    int chord_n = 0;  // notes that may still be sounding: the most cores seen
    double chord_amp[kMaxCores] = {}, chord_phase[kMaxCores] = {};

    // Percussion. Each voice fires at random moments (Poisson) at a density set by an event rate.
    struct Drum {
        double env = 0, phase = 0, t = 0;
    } hat, tick, kick;
    double hat_prev_noise = 0;
    // Rain (network): each drop is a burst of noise through its own band-pass (pitch and pan per drop).
    struct Drop {
        double env = 0, b0 = 0, a1 = 0, a2 = 0, x1 = 0, x2 = 0, y1 = 0, y2 = 0;
        PanGains pan{1, 1};
    } drop;
    // Warmth (CPU temperature): a tone that fades in and brightens as the CPU heats up.
    double warmth = 0, warm_phase = 0;  // warmth 0..1, smoothed
    // Over-temperature alarm: a two-note chime every 2 s while on.
    bool alarm = false;
    double chime_clock = 0;  // seconds into the current 2 s cycle
    struct Chime {
        double env = 0, phase = 0, hz = 0;
    } chime;
    std::uint64_t rng = 0x9E3779B97F4A7C15ULL;

    double rand01() {  // xorshift64: no locks, no allocation, fine for noise and timing jitter
        rng ^= rng << 13;
        rng ^= rng >> 7;
        rng ^= rng << 17;
        return static_cast<double>(rng >> 11) * 0x1.0p-53;
    }
};

// One-pole smoothing coefficient for a time constant in seconds.
inline double glide_coef(double seconds, double sr) { return 1.0 - std::exp(-1.0 / (seconds * sr)); }

// Render `frames` interleaved frames of `channels` from s.last. Real-time safe: no locks, no allocation.
// Used by the live audio callback and by offline WAV export, so both sound the same.
inline void render(Synth& s, float* buf, std::uint32_t frames, std::uint32_t channels) {
    const auto& p = s.params;
    const double tone_vol = p.tone_vol.load(std::memory_order_relaxed);
    const double target_hz = tone_hz(p.tone_base_hz.load(std::memory_order_relaxed),
                                     p.tone_octaves.load(std::memory_order_relaxed),
                                     metric(s.last, p.tone_src.load(std::memory_order_relaxed)));
    const double drone_vol = p.drone_vol.load(std::memory_order_relaxed);
    const double drone_base = p.drone_base_hz.load(std::memory_order_relaxed);
    const double target_drone = drone_level(p.drone_gain.load(std::memory_order_relaxed),
                                            metric(s.last, p.drone_src.load(std::memory_order_relaxed)));

    const double tone_glide = glide_coef(0.05, s.sample_rate);  // no clicks on pitch change
    const double drone_glide = glide_coef(0.3, s.sample_rate);  // swell, don't jump

    const double sr = s.sample_rate;
    const double hat_vol = p.hat_vol.load(std::memory_order_relaxed);
    const double tick_vol = p.tick_vol.load(std::memory_order_relaxed);
    const double kick_vol = p.kick_vol.load(std::memory_order_relaxed);
    const double hat_p = hits_per_sec(s.last.ctxt, p.hat_thresh.load(std::memory_order_relaxed)) / sr;
    const double tick_p = hits_per_sec(s.last.faults, p.tick_thresh.load(std::memory_order_relaxed)) / sr;
    const double kick_p = hits_per_sec(s.last.sectors, p.kick_thresh.load(std::memory_order_relaxed)) / sr;
    const double hat_decay = std::exp(-1.0 / (0.03 * sr));
    const double tick_decay = std::exp(-1.0 / (0.006 * sr));
    const double kick_decay = std::exp(-1.0 / (0.15 * sr));
    const double width = p.drum_width.load(std::memory_order_relaxed);
    const PanGains hat_pan = pan_gains(0.5 + 0.5 * width), tick_pan = pan_gains(0.5 - 0.5 * width);
    const double net_vol = p.net_vol.load(std::memory_order_relaxed);
    const double net_p = hits_per_sec(s.last.net, p.net_thresh.load(std::memory_order_relaxed)) / sr;
    const double drop_decay = std::exp(-1.0 / (0.02 * sr));
    const double temp_vol = p.temp_vol.load(std::memory_order_relaxed);
    const double alarm_vol = p.alarm_vol.load(std::memory_order_relaxed);
    const double warm_target = warmth(s.last.temp);
    const double warm_glide = glide_coef(1.0, sr);  // temperature moves slowly; so does the voice
    const int scale = p.scale.load(std::memory_order_relaxed);
    const double warm_inc = drone_base * scale_of(scale).warm / sr;  // a twelfth above the drone root: low-mid, in key
    s.alarm = alarm_on(s.alarm, s.last.temp, p.temp_alarm.load(std::memory_order_relaxed));
    const double chime_decay = std::exp(-1.0 / (0.25 * sr));

    // Core chord, in the drone's key two octaves up. Notes spread left to right by core number; each
    // note's level is its core's load squared (idle cores fall silent), scaled so a full chord stays soft.
    const int ncores = std::clamp(s.last.ncores, 0, kMaxCores);
    s.chord_n = std::max(s.chord_n, ncores);
    const double chord_gain = p.chord_vol.load(std::memory_order_relaxed) / std::sqrt(std::max(1, ncores));
    const double chord_glide = glide_coef(0.4, sr);  // swell over ~0.4 s: never clicks
    double chord_target[kMaxCores], chord_inc[kMaxCores];
    PanGains chord_pan[kMaxCores];
    // Up to 64 sines per sample is too many std::sin calls, so each note is a rotating unit vector
    // (cos, sin): one sin/cos pair per note per block, then a 2x2 rotation per sample. The phase is
    // still kept as a number and re-read every block, so rounding never builds up over time.
    double osc_c[kMaxCores], osc_s[kMaxCores], rot_c[kMaxCores], rot_s[kMaxCores];
    std::uint32_t osc_steps[kMaxCores];
    for (int k = 0; k < s.chord_n; ++k) {
        const double load = k < ncores ? std::clamp(static_cast<double>(s.last.cores[k]), 0.0, 1.0) : 0.0;
        chord_target[k] = chord_gain * load * load;
        chord_inc[k] = chord_hz(drone_base * 4, k, scale) / sr;
        chord_pan[k] = pan_gains(ncores > 1 ? 0.5 + width * (k / (ncores - 1.0) - 0.5) : 0.5);
        osc_c[k] = std::cos(kTwoPi * s.chord_phase[k]);
        osc_s[k] = std::sin(kTwoPi * s.chord_phase[k]);
        rot_c[k] = std::cos(kTwoPi * chord_inc[k]);
        rot_s[k] = std::sin(kTwoPi * chord_inc[k]);
        osc_steps[k] = 0;
    }
    for (std::uint32_t i = 0; i < frames; ++i) {
        s.hz += (target_hz - s.hz) * tone_glide;
        s.drone += (target_drone - s.drone) * drone_glide;
        if (s.drone < 1e-5 && target_drone < 1e-5) s.drone = 0;  // inaudible; stops a subnormal tail

        double v = tone_vol * std::sin(kTwoPi * s.phase);  // centre bus: tone, drone, kick
        double hat_out = 0, tick_out = 0;                  // panned voices
        s.phase += s.hz / s.sample_rate;
        s.phase -= std::floor(s.phase);

        if (s.drone > 1e-4) {
            // Root, root detuned wider as intensity rises, and a fifth.
            const double freqs[3] = {drone_base, drone_base * (1.0 + 0.03 * s.drone), drone_base * 1.5};
            double d = 0;
            for (int k = 0; k < 3; ++k) {
                d += std::sin(kTwoPi * s.drone_phase[k]);
                s.drone_phase[k] += freqs[k] / s.sample_rate;
                s.drone_phase[k] -= std::floor(s.drone_phase[k]);
            }
            v += drone_vol * s.drone * d / 3.0;
        }

        // Hi-hat (context switches): high-passed noise, 30 ms decay.
        if (s.rand01() < hat_p) {
            s.hat.env = 1;
            s.hits.hat.fetch_add(1, std::memory_order_relaxed);
        }
        if (s.hat.env > 1e-4) {
            const double noise = s.rand01() * 2 - 1;
            hat_out = hat_vol * s.hat.env * 0.5 * (noise - s.hat_prev_noise);
            s.hat_prev_noise = noise;
            s.hat.env *= hat_decay;
        }
        // Tick (page faults): 2.5 kHz blip, 6 ms decay.
        if (s.rand01() < tick_p) {
            s.tick = {1, 0, 0};
            s.hits.tick.fetch_add(1, std::memory_order_relaxed);
        }
        if (s.tick.env > 1e-4) {
            tick_out = tick_vol * s.tick.env * std::sin(kTwoPi * s.tick.phase);
            s.tick.phase += 2500.0 / sr;
            s.tick.phase -= std::floor(s.tick.phase);
            s.tick.env *= tick_decay;
        }
        // Kick (disk I/O): sine sweeping 120 -> 45 Hz, 150 ms decay.
        if (s.rand01() < kick_p) {
            s.kick = {1, 0, 0};
            s.hits.kick.fetch_add(1, std::memory_order_relaxed);
        }
        if (s.kick.env > 1e-4) {
            v += kick_vol * s.kick.env * std::sin(kTwoPi * s.kick.phase);
            s.kick.phase += (45.0 + 75.0 * std::exp(-s.kick.t / 0.03)) / sr;
            s.kick.phase -= std::floor(s.kick.phase);
            s.kick.t += 1.0 / sr;
            s.kick.env *= kick_decay;
        }

        // Warmth (CPU temperature): level and brightness both follow warmth. The 2nd and 3rd harmonics
        // (from one sin/cos pair: sin 2x = 2sc, sin 3x = s(3 - 4s^2)) fade in as it heats, so a hot CPU
        // sounds louder and edgier, never a new note.
        s.warmth += (warm_target - s.warmth) * warm_glide;
        if (s.warmth < 1e-5 && warm_target < 1e-5) s.warmth = 0;  // inaudible; stops a subnormal tail
        if (s.warmth > 1e-4) {
            const double sn = std::sin(kTwoPi * s.warm_phase), cs = std::cos(kTwoPi * s.warm_phase), w = s.warmth;
            v += temp_vol * w * (sn + 0.5 * w * 2 * sn * cs + 0.25 * w * w * sn * (3 - 4 * sn * sn)) / 1.75;
            s.warm_phase += warm_inc;
            s.warm_phase -= std::floor(s.warm_phase);
        }
        // Alarm: while over the threshold, a falling 880 -> 660 Hz chime (0.3 s apart, 250 ms decay)
        // starts every 2 s, the first one the moment the alarm turns on.
        if (s.alarm) {
            const double t0 = s.chime_clock;
            if (t0 == 0) s.chime = {1, 0, 880.0};
            s.chime_clock += 1.0 / sr;
            if (t0 < 0.3 && s.chime_clock >= 0.3) s.chime = {1, s.chime.phase, 660.0};
            if (s.chime_clock >= 2.0) s.chime_clock = 0;
        } else {
            s.chime_clock = 0;
        }
        if (s.chime.env > 1e-4) {
            v += alarm_vol * s.chime.env * std::sin(kTwoPi * s.chime.phase);
            s.chime.phase += s.chime.hz / sr;
            s.chime.phase -= std::floor(s.chime.phase);
            s.chime.env *= chime_decay;
        }

        // Rain (network): noise band-passed at a random 2.5-6 kHz (Q 4), 20 ms decay, panned at random
        // across the stereo width, so drops patter all around instead of sitting on one beat.
        double drop_l = 0, drop_r = 0;
        if (s.rand01() < net_p) {
            const double w0 = kTwoPi * (2500.0 + 3500.0 * s.rand01()) / sr, alpha = std::sin(w0) / (2 * 4.0);
            const double a0 = 1 + alpha;  // RBJ band-pass, 0 dB peak: b = {alpha, 0, -alpha}
            s.drop.b0 = alpha / a0;
            s.drop.a1 = -2 * std::cos(w0) / a0;
            s.drop.a2 = (1 - alpha) / a0;
            s.drop.pan = pan_gains(0.5 + width * (s.rand01() - 0.5));
            s.drop.env = 0.6 + 0.4 * s.rand01();  // uneven drops
        }
        if (s.drop.env > 1e-4) {
            const double x = s.rand01() * 2 - 1;
            const double y = s.drop.b0 * (x - s.drop.x2) - s.drop.a1 * s.drop.y1 - s.drop.a2 * s.drop.y2;
            s.drop.x2 = s.drop.x1, s.drop.x1 = x, s.drop.y2 = s.drop.y1, s.drop.y1 = y;
            const double d = net_vol * s.drop.env * 3.0 * y;  // x3: a narrow band keeps little of the noise
            drop_l = d * s.drop.pan.l;
            drop_r = d * s.drop.pan.r;
            s.drop.env *= drop_decay;
        }

        double chord_l = 0, chord_r = 0;
        for (int k = 0; k < s.chord_n; ++k) {
            s.chord_amp[k] += (chord_target[k] - s.chord_amp[k]) * chord_glide;
            if (s.chord_amp[k] < 1e-5) {
                if (chord_target[k] < 1e-5) s.chord_amp[k] = 0;  // silent either way; stops a subnormal tail
                continue;
            }
            const double c = s.chord_amp[k] * osc_s[k];
            chord_l += c * chord_pan[k].l;
            chord_r += c * chord_pan[k].r;
            const double oc = osc_c[k];
            osc_c[k] = oc * rot_c[k] - osc_s[k] * rot_s[k];
            osc_s[k] = osc_s[k] * rot_c[k] + oc * rot_s[k];
            ++osc_steps[k];
        }

        // Soft clip each side: stacked voices never hard-clip.
        const auto l = static_cast<float>(std::tanh(v + hat_out * hat_pan.l + tick_out * tick_pan.l + chord_l + drop_l));
        const auto r = static_cast<float>(std::tanh(v + hat_out * hat_pan.r + tick_out * tick_pan.r + chord_r + drop_r));
        const float mono = 0.5f * (l + r);
        if (s.tap) s.tap->write(mono);
        if (channels == 1) {
            *buf++ = mono;
        } else {
            *buf++ = l;
            *buf++ = r;
            for (std::uint32_t c = 2; c < channels; ++c) *buf++ = mono;  // surround layouts: rest get the mix
        }
    }
    for (int k = 0; k < s.chord_n; ++k) {
        s.chord_phase[k] += osc_steps[k] * chord_inc[k];
        s.chord_phase[k] -= std::floor(s.chord_phase[k]);
    }
}
