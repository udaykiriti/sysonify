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

    std::puts("mapping_test: ok");
}
