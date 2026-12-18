#pragma once
#include <algorithm>
#include <array>
#include <cstdlib>
#include <fstream>
#include <istream>
#include <sstream>
#include <string>

#include "mapping.hpp"

struct CpuTimes {
    unsigned long long total = 0, idle = 0;  // jiffies; total 0 = no reading
};

// The cpu lines of /proc/stat: `all` from "cpu", `core[N]` from "cpuN" for N < kMaxCores. Offline
// cores have no line and stay zero. `ncores` is one past the highest core present.
struct CpuStat {
    CpuTimes all;
    std::array<CpuTimes, kMaxCores> core{};
    int ncores = 0;
};

inline CpuStat parse_cpu_stat(std::istream& in) {
    CpuStat st;
    std::string line;
    while (std::getline(in, line) && line.rfind("cpu", 0) == 0) {
        std::istringstream ls(line);
        std::string name;
        unsigned long long user = 0, nice = 0, sys = 0, idle = 0, iowait = 0, irq = 0, softirq = 0, steal = 0;
        if (!(ls >> name >> user >> nice >> sys >> idle)) continue;
        ls >> iowait >> irq >> softirq >> steal;  // older kernels have fewer columns
        const CpuTimes t{user + nice + sys + idle + iowait + irq + softirq + steal, idle + iowait};
        if (name == "cpu") {
            st.all = t;
            continue;
        }
        char* end = nullptr;
        const long n = std::strtol(name.c_str() + 3, &end, 10);
        if (end == name.c_str() + 3 || *end || n < 0 || n >= kMaxCores) continue;
        st.core[n] = t;
        st.ncores = std::max(st.ncores, static_cast<int>(n) + 1);
    }
    return st;
}

// Busy share of the interval between two readings, 0..1. 0 when either reading is missing or the
// counters went backwards (a core re-plugged with reset counters): one quiet tick beats a spike.
inline double busy_fraction(CpuTimes prev, CpuTimes now) {
    if (prev.total == 0 || now.total <= prev.total) return 0.0;
    const double d_idle = static_cast<double>(now.idle) - static_cast<double>(prev.idle);  // iowait can dip
    return std::clamp(1.0 - d_idle / static_cast<double>(now.total - prev.total), 0.0, 1.0);
}

// CPU usage over the interval since the previous call: whole machine into m.cpu, each core into m.cores.
// The first call gives 0.
class CpuSampler {
public:
    void sample(Metrics& m) {
        std::ifstream f("/proc/stat");
        const CpuStat now = parse_cpu_stat(f);
        m.cpu = static_cast<float>(busy_fraction(prev_.all, now.all));
        m.ncores = now.ncores;
        for (int i = 0; i < kMaxCores; ++i) m.cores[i] = static_cast<float>(busy_fraction(prev_.core[i], now.core[i]));
        prev_ = now;
    }

private:
    CpuStat prev_;
};
