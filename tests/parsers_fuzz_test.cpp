// Robustness of every parser that reads text from outside the program (/proc files, a recording a user
// edited or downloaded, the settings file): deterministic pseudo-random and mutated inputs must never
// crash, hang or trip a sanitizer, and whatever is accepted must be sane. Run under ASan+UBSan in CI.
#include <cassert>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

#include "events.hpp"
#include "proctree.hpp"
#include "psi.hpp"
#include "recording.hpp"
#include "settings.hpp"

static std::uint64_t rng = 0x243F6A8885A308D3ULL;
static std::uint64_t next() {  // xorshift64: same inputs on every run
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return rng;
}
static std::size_t below(std::size_t n) { return n ? next() % n : 0; }

static const std::string kTokens[] = {
    "0", "1", "-1", "18446744073709551615", "18446744073709551616", "9223372036854775807", "-9223372036854775808",
    "99999999999999999999999999", "1e300", "-1e300", "1e-400", "nan", "inf", "-inf", "0x1p+10", "3.5", " ", "  ",
    "\t", "\n", "\r\n", ",", "=", "(", ")", "some", "full", "total=", "avg10=", "ctxt", "pgfault", "sda", "t,",
    "#", "tone_vol", "tone_src", "follow", "kick_thresh", std::string("\0", 1), "\xff\xfe", "é"};

// One mutation of `s`: truncate, drop/duplicate/flip a byte, splice a token, insert a NUL, or grow a long run.
static std::string mutate(std::string s) {
    const std::size_t pos = below(s.size() + 1);
    switch (below(8)) {
        case 0: s.resize(pos); break;
        case 1: if (pos < s.size()) s.erase(pos, 1); break;
        case 2: if (pos < s.size()) s.insert(pos, 1, s[pos]); break;
        case 3: if (pos < s.size()) s[pos] = static_cast<char>(next()); break;
        case 4: s.insert(pos, kTokens[below(std::size(kTokens))]); break;
        case 5: s.insert(pos, 1, '\0'); break;
        case 6: s.insert(pos, std::string(below(5000), "9 ,=)\n"[below(6)])); break;
        default: s.insert(pos, kTokens[below(std::size(kTokens))]); s.insert(0, kTokens[below(std::size(kTokens))]);
    }
    return s;
}

static std::string random_text() {
    std::string s;
    for (std::size_t i = 0, n = below(40); i < n; ++i) s += kTokens[below(std::size(kTokens))];
    return s;
}

// Each corpus entry: a valid input, then `rounds` inputs built from 1..4 stacked mutations or pure noise.
template <typename F>
static void fuzz(const std::vector<std::string>& corpus, int rounds, F check) {
    for (const auto& seed : corpus) {
        check(seed);
        for (int i = 0; i < rounds; ++i) {
            std::string s = below(8) == 0 ? random_text() : seed;
            for (std::size_t k = 0, n = 1 + below(4); k < n; ++k) s = mutate(std::move(s));
            check(s);
        }
    }
}

int main() {
    const std::string long_line(1 << 16, '7');  // 64 KB, no newline

    fuzz({"42 (ninja) S 1 42 42 0 -1 4194560 100 0 0 0 30 12 5 6 20 0 1 0 100 1000 500 18446744073709551615\n",
          "9 (evil ) name) R 3 1 1 0 -1 0 0 0 0 0 1 2 3 4 20 0 1 0 5 6 7",
          "7 (x) S 1 7 7 0 -1 0 0 0 0 0 1 1 9223372036854775807 9223372036854775807 20 0 1 0 1 1 1",
          "1 (a) S 1 1 1 0 -1 0 0 0 0 0 18446744073709551615 18446744073709551615 0 0 0 0 1 0 1 1 1", long_line},
         2000, [](const std::string& s) {
             if (const auto p = parse_proc_stat(s)) assert(p->comm.size() < s.size());
         });

    fuzz({"some avg10=0.00 avg60=0.00 avg300=0.00 total=123456\nfull avg10=0.00 avg60=0.00 avg300=0.00 total=1\n",
          "some total=18446744073709551615\n", "some total=-5\n", long_line},
         2000, [](const std::string& s) { (void)parse_psi_some_total(s); });

    fuzz({"cpu  1 2 3 4\nctxt 123456\nbtime 1\n", "pgfault 10\npgmajfault 3\n", "ctxt 99999999999999999999999\n",
          long_line},
         2000, [](const std::string& s) {
             (void)parse_keyed(s, "ctxt");
             (void)parse_keyed(s, "pgfault");
         });

    fuzz({"   8       0 sda 100 0 1000 0 50 0 400 0 0 0 0\n   8       1 sda1 1 0 5 0 1 0 5 0 0 0 0\n",
          " 259 0 nvme0n1 18446744073709551615 0 18446744073709551615 0 0 0 18446744073709551615\n", long_line},
         2000, [](const std::string& s) { (void)parse_diskstats_sectors(s, [](const std::string&) { return true; }); });

    fuzz({std::string(kCsvHeader) + "\n0,0.5,0.01,0,0,1000,200,0\n0.1,1,0,0.2,0.3,9e4,1e5,7\n",
          "0,0,0,0,0,1e300,1e300,1e300\n", "0,2,2,2,2,0,0,0\r\n", "0,0,0,0,0,0,0," + long_line + "\n"},
         1500, [](const std::string& s) {
             std::istringstream in(s);
             std::string err;
             if (const auto rec = parse_recording(in, err)) {
                 assert(!rec->empty());
                 for (const auto& m : *rec) {
                     for (float r : {m.cpu, m.mem, m.tree_cpu, m.tree_mem}) assert(r >= 0.f && r <= 1.f);
                     for (float r : {m.ctxt, m.faults, m.sectors}) assert(std::isfinite(r) && r >= 0.f);
                 }
             } else {
                 assert(!err.empty());
             }
         });

    std::ostringstream saved;
    save_settings(Params{}, "firefox", saved);
    fuzz({saved.str(), "tone_vol=1e300\nkick_thresh=-1e300\ntone_src=3\ndrone_src=1e300\n",
          "tone_vol=\nfollow=" + long_line + "\n=\n#tone_vol=0.4\n"},
         1500, [](const std::string& s) {
             Params p;
             std::string follow;
             std::istringstream in(s);
             load_settings(p, follow, in);
             assert(follow.size() <= 63);
             for (const auto& fs : kFloatSettings) {
                 const float v = (p.*fs.field).load();
                 assert(std::isfinite(v) && v >= fs.lo && v <= fs.hi);
             }
             for (const auto& [key, field] : kSourceSettings) assert((p.*field).load() >= 0 && (p.*field).load() < kSrcCount);
         });

    std::puts("parsers_fuzz_test: ok");
}
