#pragma once
// Replay clock: where a replay is in a recording (pause, speed, loop, seek). The caller passes the time
// in seconds on any steady clock, so tests drive it by hand. Not thread-safe: main.cpp keeps it under Shared::mu.
#include <algorithm>
#include <cmath>
#include <cstddef>

#include "recording.hpp"

class ReplayClock {
public:
    // Start `rows` rows from the beginning, playing. Speed and loop are kept: they are the user's choice.
    void start(std::size_t rows, double now) {
        rows_ = rows;
        paused_ = false;
        pos_ = 0;
        at_ = now;
    }

    double total() const { return static_cast<double>(rows_) * kStepSeconds; }
    double speed() const { return speed_; }
    bool paused() const { return paused_; }
    bool loop() const { return loop_; }

    // Seconds into the recording: 0..total, wrapped when looping.
    double position(double now) const {
        const double p = raw(now);
        if (loop_ && rows_ > 0) return std::fmod(p, total());
        return std::min(p, total());
    }
    // Played to the end (never when looping a non-empty recording).
    bool ended(double now) const { return rows_ == 0 || (!loop_ && raw(now) >= total()); }
    // The row to feed at `now`; only meaningful while !ended(now).
    std::size_t row(double now) const {
        if (rows_ == 0) return 0;
        // epsilon: 0.3 / 0.1 is 2.999..., which would truncate to the row before
        return std::min(static_cast<std::size_t>(position(now) / kStepSeconds + 1e-6), rows_ - 1);
    }

    // Every change re-anchors at the current position, so it never jumps.
    void set_paused(bool p, double now) {
        rebase(now);
        paused_ = p;
    }
    void set_speed(double s, double now) {
        rebase(now);
        speed_ = s;
    }
    void set_loop(bool l, double now) {
        rebase(now);
        loop_ = l;
    }
    void seek(double t, double now) {
        pos_ = std::clamp(t, 0.0, total());
        at_ = now;
    }

private:
    double raw(double now) const { return pos_ + (paused_ ? 0.0 : (now - at_) * speed_); }
    void rebase(double now) {
        pos_ = position(now);
        at_ = now;
    }

    std::size_t rows_ = 0;
    double pos_ = 0, at_ = 0;  // position `pos_` seconds at time `at_`
    double speed_ = 1;
    bool paused_ = false, loop_ = false;
};
