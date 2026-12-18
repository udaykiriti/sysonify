// Self-check for the replay clock: rows at given times, pause, speed, seek, loop, edge cases.
#include <cassert>
#include <cmath>

#include "replay.hpp"

static bool near(double a, double b) { return std::fabs(a - b) < 1e-9; }

int main() {
    // 10 rows = 1 s, started at t = 100 (any clock origin works).
    ReplayClock c;
    c.start(10, 100);
    assert(near(c.total(), 1.0) && !c.paused() && c.speed() == 1 && !c.loop());
    assert(c.row(100) == 0 && c.row(100.05) == 0 && c.row(100.1) == 1 && c.row(100.3) == 3 && c.row(100.95) == 9);
    assert(!c.ended(100.95) && c.ended(101) && c.row(105) == 9 && near(c.position(105), 1.0));

    // Pause holds the position (and row); resume continues from there without a jump.
    c.start(10, 0);
    c.set_paused(true, 0.42);
    assert(c.paused() && near(c.position(0.42), 0.42) && near(c.position(50), 0.42) && c.row(50) == 4);
    assert(!c.ended(50));  // paused never ends
    c.set_paused(false, 50);
    assert(near(c.position(50), 0.42) && near(c.position(50.1), 0.52) && c.row(50.1) == 5);

    // Seeking while paused moves and stays put.
    c.set_paused(true, 50.2);
    c.seek(0.75, 60);
    assert(c.paused() && near(c.position(60), 0.75) && near(c.position(99), 0.75) && c.row(99) == 7);

    // 2x reaches the end in half the time; changing speed mid-way does not jump.
    c.start(10, 0);
    c.set_speed(2, 0);
    assert(!c.ended(0.49) && c.ended(0.5) && c.row(0.25) == 5);
    c.start(10, 0);  // speed is kept across starts
    assert(c.speed() == 2);
    c.set_speed(0.25, 0.2);  // at 0.4 s
    assert(near(c.position(0.2), 0.4) && near(c.position(1.2), 0.65) && !c.ended(2.59) && c.ended(2.6));
    c.set_speed(1, 0);

    // Seek clamps to [0, total].
    c.start(10, 0);
    c.seek(-3, 1);
    assert(near(c.position(1), 0) && c.row(1) == 0);
    c.seek(7, 1);
    assert(near(c.position(1), 1.0) && c.ended(1));

    // Loop wraps instead of ending; turning it off mid-way keeps the wrapped position.
    c.start(10, 0);
    c.set_loop(true, 0);
    assert(!c.ended(2.35) && near(c.position(2.35), 0.35) && c.row(2.35) == 3);
    c.seek(1.0, 3);  // seek to the end while looping: back to the start
    assert(c.row(3) == 0 && !c.ended(3));
    c.set_loop(false, 3.25);
    assert(near(c.position(3.25), 0.25) && !c.ended(3.9) && c.ended(4));

    // Empty recording: ended at once, even looping; never divides by zero.
    ReplayClock e;
    e.start(0, 0);
    assert(e.ended(0) && e.row(0) == 0 && near(e.position(5), 0));
    e.set_loop(true, 0);
    assert(e.ended(1) && near(e.position(1), 0));
    e.seek(3, 1);
    assert(near(e.position(1), 0));

    // One row: plays row 0 for 0.1 s.
    ReplayClock one;
    one.start(1, 0);
    assert(one.row(0) == 0 && one.row(0.09) == 0 && !one.ended(0.09) && one.ended(0.1));
    one.set_loop(true, 0);
    assert(one.row(7.05) == 0 && !one.ended(7.05));
}
