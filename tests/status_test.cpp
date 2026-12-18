// Self-check for the terminal status line.
#include <cassert>
#include <cstdio>

#include "status.hpp"

static bool has(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }

int main() {
    StatusInfo i;
    i.m = {0.5f, 0.02f, 0.1f, 0.03f, 4000, 1500, 300};
    i.tone_hz = 311.1;
    auto s = format_status(i);
    assert(has(s, "CPU  50.0% ->  311 Hz"));
    assert(has(s, "mem stall  2.0%"));
    assert(has(s, "ctxt   4000/s") && has(s, "faults   1500/s") && has(s, "disk    150 KB/s"));
    assert(!has(s, "followed") && !has(s, "REC") && !has(s, "REPLAY") && !has(s, "temp"));  // no sensor
    i.m.temp = 67.4f;
    assert(has(format_status(i), "disk    150 KB/s | temp  67 C"));

    i.psi_ok = false;
    i.following = true;
    i.tree_procs = 4;
    i.recording = i.replaying = true;
    s = format_status(i);
    assert(!has(s, "mem stall"));
    assert(has(s, "followed 4 procs 10.0% CPU  3.0% RAM"));
    assert(has(s, "| REC") && has(s, "| REPLAY"));

    // Huge values never overflow the buffer.
    i.m = {1, 1, 1, 1, 1e30f, 1e30f, 1e30f};
    i.tone_hz = 1e30;
    s = format_status(i);
    assert(s.size() < 256);

    // Width: cut to one less than the terminal (the cursor needs a cell), untouched if it fits.
    assert(fit_width("abcdef", 4) == "abc");
    assert(fit_width("abc", 80) == "abc");
    assert(fit_width("abc", 0) == "abc");    // unknown width
    assert(fit_width("abc", -1) == "abc");

    std::puts("status_test: ok");
}
