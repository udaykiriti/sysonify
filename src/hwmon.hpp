#pragma once
// CPU temperature from hwmon (/sys/class/hwmon/hwmon*/): any user can read it, no driver or root needed.
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>

// How good a hwmon `name` is as the CPU sensor: 0 = a CPU driver (AMD k10temp/zenpower, Intel coretemp,
// ARM SoC cpu_thermal), 1 = the ACPI thermal zone (often the CPU, sometimes the board), -1 = not a CPU.
inline int cpu_sensor_rank(std::string_view name) {
    if (name == "k10temp" || name == "zenpower" || name == "coretemp" || name == "cpu_thermal") return 0;
    if (name == "acpitz") return 1;
    return -1;
}

// A temp*_input file's text (millidegrees C, e.g. "45250\n") to degrees. nullopt for junk, and for values
// outside -50..150 C: a disconnected or broken sensor reads e.g. -128 or 255 and must not win "hottest".
inline std::optional<double> parse_millideg(const std::string& text) {
    char* end = nullptr;
    const long long v = std::strtoll(text.c_str(), &end, 10);
    if (end == text.c_str()) return std::nullopt;
    while (*end == '\n' || *end == ' ') ++end;
    if (*end || v <= -50000 || v >= 150000) return std::nullopt;
    return static_cast<double>(v) / 1000.0;
}

inline std::string read_small_file(const std::filesystem::path& p) {
    std::ifstream f(p);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// The CPU sensor's directory under `root` (normally /sys/class/hwmon), or empty if there is none. The best
// rank wins; on a tie the lowest hwmon number, so the choice is the same on every run.
inline std::filesystem::path find_cpu_hwmon(const std::filesystem::path& root) {
    std::filesystem::path best;
    int best_rank = std::numeric_limits<int>::max();
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(root, ec)) {
        std::string name = read_small_file(e.path() / "name");
        while (!name.empty() && (name.back() == '\n' || name.back() == ' ')) name.pop_back();
        const int rank = cpu_sensor_rank(name);
        if (rank < 0) continue;
        const std::string d = e.path().filename().string(), b = best.filename().string();
        // hwmon2 before hwmon10: shorter name first, then alphabetical
        if (rank < best_rank || (rank == best_rank && (d.size() < b.size() || (d.size() == b.size() && d < b)))) {
            best = e.path();
            best_rank = rank;
        }
    }
    return best;
}

// Hottest temp*_input in `dir` in degrees C; NaN if none reads as a sane value.
inline float read_max_temp(const std::filesystem::path& dir) {
    float hottest = std::numeric_limits<float>::quiet_NaN();
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
        const std::string f = e.path().filename().string();
        if (f.rfind("temp", 0) != 0 || !f.ends_with("_input")) continue;
        if (const auto t = parse_millideg(read_small_file(e.path())); t && !(*t <= hottest))  // NaN: first wins
            hottest = static_cast<float>(*t);
    }
    return hottest;
}

// Finds the sensor once; each sample then reads only its temp*_input files (a few microseconds).
// shortcut: a CPU driver loaded after start (modprobe k10temp) is not picked up until restart.
class TempSampler {
public:
    explicit TempSampler(const std::filesystem::path& root = "/sys/class/hwmon") : dir_(find_cpu_hwmon(root)) {}
    float sample() const { return dir_.empty() ? std::numeric_limits<float>::quiet_NaN() : read_max_temp(dir_); }
    const std::filesystem::path& dir() const { return dir_; }

private:
    std::filesystem::path dir_;
};
