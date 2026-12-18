#pragma once
// One-line live status for the terminal, rewritten in place every sample.
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <string>

#include "mapping.hpp"

struct StatusInfo {
    Metrics m;
    double tone_hz = 0;
    bool psi_ok = true;
    bool following = false;
    int tree_procs = 0;
    bool recording = false;
    bool replaying = false;
};

// Append to buf at offset n, never past size; the attribute lets the compiler check each format.
__attribute__((format(printf, 4, 5))) inline void appendf(char* buf, std::size_t size, std::size_t& n,
                                                          const char* fmt, ...) {
    if (n >= size) return;
    va_list ap;
    va_start(ap, fmt);
    const int w = std::vsnprintf(buf + n, size - n, fmt, ap);
    va_end(ap);
    if (w > 0) n = std::min(size - 1, n + static_cast<std::size_t>(w));
}

inline std::string format_status(const StatusInfo& s) {
    char buf[256] = "";
    std::size_t n = 0;
#define add(...) appendf(buf, sizeof buf, n, __VA_ARGS__)
    add("CPU %5.1f%% -> %4.0f Hz", s.m.cpu * 100.0, s.tone_hz);
    if (s.psi_ok) add(" | mem stall %4.1f%%", s.m.mem * 100.0);
    add(" | ctxt %6.0f/s | faults %6.0f/s | disk %6.0f KB/s", s.m.ctxt, s.m.faults, s.m.sectors / 2.0);
    if (!std::isnan(s.m.temp)) add(" | temp %3.0f C", s.m.temp);  // plain C: the width cut counts bytes
    if (s.following) add(" | followed %d procs %4.1f%% CPU %4.1f%% RAM", s.tree_procs, s.m.tree_cpu * 100.0, s.m.tree_mem * 100.0);
    if (s.recording) add(" | REC");
    if (s.replaying) add(" | REPLAY");
#undef add
    return buf;
}

// Cut to `cols` so the line never wraps: \r only returns to the start of the last row, so a wrapped
// status line would leave a stale copy behind on every update. cols <= 0 means unknown: no cut.
inline std::string fit_width(std::string line, int cols) {
    if (cols > 1 && line.size() >= static_cast<std::size_t>(cols)) line.resize(static_cast<std::size_t>(cols - 1));
    return line;
}
