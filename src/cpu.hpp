#pragma once
#include <fstream>
#include <string>

// Whole-machine CPU usage from the first line of /proc/stat, as a fraction 0..1
// over the interval since the previous call. The first call returns 0.
class CpuSampler {
public:
    double sample() {
        std::ifstream f("/proc/stat");
        std::string cpu;
        unsigned long long user = 0, nice = 0, sys = 0, idle = 0, iowait = 0, irq = 0, softirq = 0, steal = 0;
        if (!(f >> cpu >> user >> nice >> sys >> idle >> iowait >> irq >> softirq >> steal)) return 0.0;

        const auto idle_all = idle + iowait;
        const auto total = user + nice + sys + idle_all + irq + softirq + steal;
        const auto d_total = total - prev_total_;
        const auto d_idle = idle_all - prev_idle_;
        const bool first = prev_total_ == 0;
        prev_total_ = total;
        prev_idle_ = idle_all;
        if (first || d_total == 0) return 0.0;
        return 1.0 - static_cast<double>(d_idle) / static_cast<double>(d_total);
    }

private:
    unsigned long long prev_total_ = 0, prev_idle_ = 0;
};
