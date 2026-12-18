// Self-check for the metric-to-sound mappings.
#include <cassert>
#include <cmath>
#include <cstdio>

#include "mapping.hpp"

static bool near(double a, double b) { return std::fabs(a - b) < 1e-9; }

int main() {
    assert(near(tone_hz(110, 3, 0.0), 110));
    assert(near(tone_hz(110, 3, 1.0), 880));
    assert(near(tone_hz(110, 3, 1.0 / 3), 220));  // one octave per third

    assert(near(drone_level(4, 0.0), 0));
    assert(near(drone_level(4, 0.25), 1));
    assert(near(drone_level(4, 0.9), 1));   // clamped
    assert(near(drone_level(4, -0.1), 0));  // never NaN from sqrt of a negative
    assert(near(drone_level(1, 0.25), 0.5));

    Metrics m{0.3f, 0.7f, 0.1f, 0.2f};
    assert(metric(m, kSrcCpu) == 0.3f);
    assert(metric(m, kSrcMem) == 0.7f);
    assert(metric(m, kSrcTreeCpu) == 0.1f);
    assert(metric(m, kSrcTreeMem) == 0.2f);
    assert(metric(m, 99) == 0.3f);  // out-of-range source falls back to CPU, never reads garbage

    // Pan: centre is full on both sides; edges silence the far side; out of range is clamped.
    auto pg = pan_gains(0.5);
    assert(near(pg.l, 1) && near(pg.r, 1));
    pg = pan_gains(1.0);
    assert(near(pg.l, 0) && near(pg.r, 1));
    pg = pan_gains(0.0);
    assert(near(pg.l, 1) && near(pg.r, 0));
    pg = pan_gains(0.8);
    assert(near(pg.l, 0.4) && near(pg.r, 1));
    pg = pan_gains(7.0);
    assert(near(pg.l, 0) && near(pg.r, 1));

    // Core chord: pentatonic degrees, an octave every 5 cores, repeats after 15 slightly detuned.
    assert(near(chord_hz(220, 0), 220));
    assert(near(chord_hz(220, 3), 220 * std::exp2(7 / 12.0)));
    assert(near(chord_hz(220, 5), 440));
    assert(near(chord_hz(220, 10), 880));
    assert(chord_hz(220, 15) > 220 && chord_hz(220, 15) < 221);

    assert(chord_hz(220, 3, 0) == chord_hz(220, 3));  // scale 0 is the old pentatonic

    // Scales: start on the root, strictly ascending, inside one octave; the warmth voice is a pure twelfth
    // where the scale has a fifth.
    static_assert(kScaleCount == 6);
    for (const Scale& sc : kScales) {
        assert(sc.n >= 5 && sc.n <= 7 && sc.semis[0] == 0);
        bool fifth = false;
        for (int i = 0; i < sc.n; ++i) {
            assert(sc.semis[i] >= 0 && sc.semis[i] < 12);
            if (i) assert(sc.semis[i] > sc.semis[i - 1]);
            fifth |= sc.semis[i] == 7;
        }
        assert(fifth ? sc.warm == 3.0 : sc.warm > 2.0 && sc.warm < 4.0);
        // Core n starts the next octave; 3n cores is one lap.
        assert(near(chord_hz(110, sc.n, &sc - kScales), 220));
        assert(chord_hz(110, 3 * sc.n, &sc - kScales) > 110 && chord_hz(110, 3 * sc.n, &sc - kScales) < 111);
    }
    assert(near(chord_hz(220, 1, 1), 220 * std::exp2(3 / 12.0)));     // minor pentatonic: minor third
    assert(near(chord_hz(220, 6, 5), 440));                           // whole-tone: 6 notes per octave
    assert(chord_hz(220, 1, 99) == chord_hz(220, 1, kScaleCount - 1)); // out-of-range scale is clamped

    // Key: the default drone (55 Hz) is exactly A, so the default root changes nothing.
    const Params def;
    assert(def.root == 9 && def.scale == 0 && nearest_note(def.drone_base_hz) == 9);
    assert(near(root_hz(9, 55), 55) && near(root_hz(9, 110), 110));
    assert(near(root_hz(0, 40), 55 * std::exp2(-9 / 12.0)));      // C1 32.7 Hz
    assert(near(root_hz(0, 55), 110 * std::exp2(-9 / 12.0)));     // C2 65.4 Hz is nearer 55 than C1
    assert(near(root_hz(0, 30), 55 * std::exp2(-9 / 12.0)));
    assert(near(root_hz(11, 220), 55 * std::exp2(2 / 12.0) * 2));  // B2, not B3 (247 Hz is past 220)
    for (int n = 0; n < 12; ++n)
        for (double near_hz : {1.0, 30.0, 55.0, 100.0, 220.0, 1e6}) {
            const double f = root_hz(n, near_hz);
            assert(f >= 30 && f <= 220 && nearest_note(f) == n);
        }
    assert(nearest_note(60) == 11 && nearest_note(65.4) == 0);

    std::puts("mapping_test: ok");
}
