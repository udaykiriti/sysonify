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

    // /proc/net/dev: headers skipped, lo excluded by the predicate, no space after the colon, junk lines.
    const std::string netdev =
        "Inter-|   Receive                                                |  Transmit\n"
        " face |bytes    packets errs drop fifo frame compressed multicast|bytes    packets errs drop fifo colls carrier compressed\n"
        "    lo:  702148    5901    0    0    0     0          0         0   702148    5901    0    0    0     0       0          0\n"
        "  wlo1: 1000  2 0 8 0 0 0 0 500 1 0 50 0 0 0 0\n"
        "eth0:20 1 0 0 0 0 0 0 30 1 0 0 0 0 0 0\n"
        "docker0: 999 1 0 0 0 0 0 0 999 1 0 0 0 0 0 0\n"
        "short: 1 2 3\n"
        ": 1 2 3 4 5 6 7 8 9\n";
    auto nic = [](const std::string& n) { return n != "lo" && n != "docker0"; };
    const NetCounts n0 = parse_net_dev(netdev, nic);
    assert(n0.size() == 2 && n0[0] == (std::pair<std::string, unsigned long long>{"wlo1", 1500}) && n0[1].second == 50);
    // Deltas: normal growth; a counter that went backwards (wrap/reset) gives 0; an interface appearing
    // with a big counter or disappearing adds nothing.
    assert(net_bytes_delta(n0, n0) == 0);
    assert(net_bytes_delta(n0, {{"wlo1", 2500}, {"eth0", 50}}) == 1000);
    assert(net_bytes_delta(n0, {{"wlo1", 100}, {"eth0", 80}}) == 30);              // wlo1 reset
    assert(net_bytes_delta(n0, {{"eth0", 60}, {"usb0", 1ULL << 50}}) == 10);         // wlo1 gone, usb0 new
    assert(net_bytes_delta({}, n0) == 0);                                           // first sample
    assert(!is_physical_nic("lo") && !is_physical_nic("") && !is_physical_nic("..") && !is_physical_nic("a/b"));

    // Live: rates are finite and non-negative.
    EventSampler ev;
    ev.sample();
    const auto r = ev.sample();
    assert(r.ctxt >= 0 && r.faults >= 0 && r.sectors >= 0 && r.net >= 0 && std::isfinite(r.ctxt) && std::isfinite(r.net));

    // Hits: nothing at or below threshold, +4 hits/s per doubling, capped.
    assert(hits_per_sec(500, 1000) == 0);
    assert(hits_per_sec(1000, 1000) == 0);
    assert(std::fabs(hits_per_sec(2000, 1000) - 4) < 1e-9);
    assert(std::fabs(hits_per_sec(4000, 1000) - 8) < 1e-9);
    assert(hits_per_sec(1e12, 1000) == kMaxHitsPerSec);
    assert(hits_per_sec(5000, 0) == 0);  // bad threshold: silence, not a division by zero

    std::puts("events_test: ok");
}
