#pragma once
#include <chrono>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>

// Parse the "some ... total=<us>" field from a PSI file's contents.
// Returns nullopt if the line is missing or malformed.
inline std::optional<unsigned long long> parse_psi_some_total(const std::string& text) {
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("some ", 0) != 0) continue;
        const auto pos = line.find("total=");
        if (pos == std::string::npos) return std::nullopt;
        try {
            return std::stoull(line.substr(pos + 6));
        } catch (...) {
            return std::nullopt;
        }
    }
    return std::nullopt;
}

// Fraction of wall time (0..1) in which at least one task stalled on memory, since the last call.
// Uses the raw "total" counter rather than avg10, so the drone reacts in ~100 ms, not 10 s.
class MemPressureSampler {
public:
    explicit MemPressureSampler(std::string path = "/proc/pressure/memory") : path_(std::move(path)) {}

    // nullopt if PSI is unavailable (kernel built without it, or psi=0 on the command line).
    std::optional<double> sample() {
        std::ifstream f(path_);
        if (!f) return std::nullopt;
        std::stringstream ss;
        ss << f.rdbuf();
        const auto total = parse_psi_some_total(ss.str());
        if (!total) return std::nullopt;

        const auto now = std::chrono::steady_clock::now();
        const bool first = !prev_;
        const auto d_us = first ? 0 : *total - *prev_;
        const auto dt_us = std::chrono::duration_cast<std::chrono::microseconds>(now - prev_time_).count();
        prev_ = total;
        prev_time_ = now;
        if (first || dt_us <= 0) return 0.0;
        const double frac = static_cast<double>(d_us) / static_cast<double>(dt_us);
        return frac > 1.0 ? 1.0 : frac;
    }

private:
    std::string path_;
    std::optional<unsigned long long> prev_;
    std::chrono::steady_clock::time_point prev_time_{};
};
