// Self-check for event counter parsing and the rate-to-hits mapping.
#include <cassert>
#include <cmath>
#include <cstdio>

#include "events.hpp"
#include "mapping.hpp"

int main() {
    const std::string stat = "cpu  1 2 3 4\ncpu0 1 2 3 4\nintr 99 1 2 3\nctxt 123456\nbtime 1\n";
    assert(parse_keyed(stat, "ctxt") == 123456ULL);
    assert(!parse_keyed(stat, "nope"));
    assert(!parse_keyed("ctxt\n", "ctxt"));  // key with no value
    // "cpu" must not match "cpu0", and a value on another key's line must not leak.
    assert(parse_keyed("pgfault 10\npgmajfault 3\n", "pgmajfault") == 3ULL);

    const std::string disk =
        " 259       0 nvme0n1 100 0 1000 0 50 0 400 0 0 0 0\n"
        " 259       1 nvme0n1p1 100 0 1000 0 50 0 400 0 0 0 0\n"
        "   7       0 loop0 5 0 80 0 0 0 0 0 0 0 0\n"
        "   8       0 sda 1 0 10 0 1 0 20\n"
        "garbage\n";
    auto whole = [](const std::string& n) { return n == "nvme0n1" || n == "sda"; };
    assert(parse_diskstats_sectors(disk, whole) == 1000 + 400 + 10 + 20);

    // Live: rates are finite and non-negative.
    EventSampler ev;
    ev.sample();
    const auto r = ev.sample();
    assert(r.ctxt >= 0 && r.faults >= 0 && r.sectors >= 0 && std::isfinite(r.ctxt));

    // Hits: nothing at or below threshold, +4 hits/s per doubling, capped.
    assert(hits_per_sec(500, 1000) == 0);
    assert(hits_per_sec(1000, 1000) == 0);
    assert(std::fabs(hits_per_sec(2000, 1000) - 4) < 1e-9);
    assert(std::fabs(hits_per_sec(4000, 1000) - 8) < 1e-9);
    assert(hits_per_sec(1e12, 1000) == kMaxHitsPerSec);
    assert(hits_per_sec(5000, 0) == 0);  // bad threshold: silence, not a division by zero

    std::puts("events_test: ok");
}
