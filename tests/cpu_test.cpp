// Self-check for the /proc/stat parser and per-core load.
#include <cassert>
#include <cmath>
#include <cstdio>
#include <sstream>

#include "cpu.hpp"

static CpuStat parse(const char* text) {
    std::istringstream in(text);
    return parse_cpu_stat(in);
}

int main() {
    // cpu2 offline (no line), cpu99 past the limit (ignored), non-cpu lines end the scan.
    const auto a = parse(
        "cpu  400 0 100 400 100 0 0 0 0 0\n"
        "cpu0 100 0 0 100 0 0 0 0 0 0\n"
        "cpu1 200 0 50 100 50 0 0 0 0 0\n"
        "cpu3 100 0 50 200 50 0 0 0 0 0\n"
        "cpu99 1 1 1 1 1 1 1 1 0 0\n"
        "intr 12345\n"
        "cpu5 1 1 1 1\n");  // after a non-cpu line: not read
    assert(a.all.total == 1000 && a.all.idle == 500);
    assert(a.ncores == 4);
    assert(a.core[0].total == 200 && a.core[0].idle == 100);
    assert(a.core[2].total == 0);  // offline
    assert(a.core[5].total == 0);

    // Next tick: cpu0 fully busy, cpu1 idle, cpu2 back online (no previous reading), cpu3's counters reset.
    const auto b = parse(
        "cpu  500 0 100 500 100 0 0 0 0 0\n"
        "cpu0 200 0 0 100 0 0 0 0 0 0\n"
        "cpu1 200 0 50 200 50 0 0 0 0 0\n"
        "cpu2 50 0 0 50 0 0 0 0 0 0\n"
        "cpu3 1 0 0 1 0 0 0 0 0 0\n");
    assert(std::fabs(busy_fraction(a.all, b.all) - 0.5) < 1e-12);
    assert(busy_fraction(a.core[0], b.core[0]) == 1.0);
    assert(busy_fraction(a.core[1], b.core[1]) == 0.0);
    assert(busy_fraction(a.core[2], b.core[2]) == 0.0);  // just came online: no spike
    assert(busy_fraction(a.core[3], b.core[3]) == 0.0);  // counters went backwards: no spike
    assert(busy_fraction(b.core[3], a.core[3]) >= 0.0 && busy_fraction(b.core[3], a.core[3]) <= 1.0);
    assert(busy_fraction(b.core[0], b.core[0]) == 0.0);  // no time passed
    // iowait ticking backwards while total grows stays within 0..1.
    assert(busy_fraction({100, 90}, {110, 80}) == 1.0);

    // Old 4-column format and junk lines.
    const auto c = parse("cpu 1 2 3 4\ncpux 1 2 3 4\ncpu0 1 2\n");
    assert(c.all.total == 10 && c.all.idle == 4 && c.ncores == 0);

    // The live sampler runs and stays in range.
    CpuSampler s;
    Metrics m;
    s.sample(m);
    s.sample(m);
    assert(m.cpu >= 0 && m.cpu <= 1 && m.ncores >= 0 && m.ncores <= kMaxCores);
    for (float x : m.cores) assert(x >= 0 && x <= 1);

    std::puts("cpu_test: ok");
}
