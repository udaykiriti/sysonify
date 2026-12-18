#pragma once
// Sound settings saved between runs as key=value lines in $XDG_CONFIG_HOME/sysonify/settings.ini.
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>

#include "mapping.hpp"

struct FloatSetting {
    const char* key;
    std::atomic<float> Params::*field;
    float lo, hi;  // same ranges as the GUI sliders; a hand-edited file can't push past them
};
inline constexpr FloatSetting kFloatSettings[] = {
    {"tone_vol", &Params::tone_vol, 0.f, 0.5f},
    {"tone_base_hz", &Params::tone_base_hz, 40.f, 880.f},
    {"tone_octaves", &Params::tone_octaves, 0.f, 5.f},
    {"drone_vol", &Params::drone_vol, 0.f, 0.5f},
    {"drone_base_hz", &Params::drone_base_hz, 30.f, 220.f},
    {"drone_gain", &Params::drone_gain, 1.f, 50.f},
    {"hat_vol", &Params::hat_vol, 0.f, 0.5f},
    {"hat_thresh", &Params::hat_thresh, 100.f, 1e6f},
    {"tick_vol", &Params::tick_vol, 0.f, 0.5f},
    {"tick_thresh", &Params::tick_thresh, 100.f, 1e6f},
    {"kick_vol", &Params::kick_vol, 0.f, 0.5f},
    {"kick_thresh", &Params::kick_thresh, 2.f, 2e5f},  // sectors/s (the GUI shows KB/s = half)
    {"net_vol", &Params::net_vol, 0.f, 0.5f},
    {"net_thresh", &Params::net_thresh, 1024.f, 1.024e9f},  // bytes/s (the GUI shows KB/s = /1024)
    {"drum_width", &Params::drum_width, 0.f, 1.f},
    {"chord_vol", &Params::chord_vol, 0.f, 0.5f},
    {"temp_vol", &Params::temp_vol, 0.f, 0.5f},
    {"alarm_vol", &Params::alarm_vol, 0.f, 0.5f},
    {"temp_alarm", &Params::temp_alarm, 50.f, 110.f},  // degrees C
};
inline constexpr std::pair<const char*, std::atomic<int> Params::*> kSourceSettings[] = {
    {"tone_src", &Params::tone_src},
    {"drone_src", &Params::drone_src},
};

// OSC output target (osc.hpp). Off by default: sysonify sends nothing unless asked.
struct OscSettings {
    bool enabled = false;
    std::string host = "127.0.0.1";
    int port = 57120;  // SuperCollider's sclang
    bool operator==(const OscSettings&) const = default;
};

inline void reset_settings(Params& p) {
    const Params def;
    for (const auto& s : kFloatSettings) (p.*s.field).store((def.*s.field).load());
    for (const auto& [key, field] : kSourceSettings) (p.*field).store((def.*field).load());
}

inline std::string settings_path() {
    namespace fs = std::filesystem;
    if (const char* x = std::getenv("XDG_CONFIG_HOME"); x && *x) return (fs::path(x) / "sysonify/settings.ini").string();
    const char* home = std::getenv("HOME");
    return (fs::path(home ? home : ".") / ".config/sysonify/settings.ini").string();
}

// Apply what the file holds; anything missing, unknown, malformed or non-finite keeps its current value.
inline void load_settings(Params& p, std::string& follow, std::istream& in, OscSettings* osc = nullptr) {
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto eq = line.find('=');
        if (eq == std::string::npos || line[0] == '#') continue;
        const std::string key = line.substr(0, eq), val = line.substr(eq + 1);

        if (key == "follow") {
            follow = val.substr(0, 63);  // the GUI's follow box holds 63 chars
            continue;
        }
        if (key == "osc_host") {
            if (osc && !val.empty()) osc->host = val.substr(0, 255);  // the GUI's host box holds 255 chars
            continue;
        }
        char* end = nullptr;
        const double v = std::strtod(val.c_str(), &end);
        if (val.empty() || *end != '\0' || !std::isfinite(v)) continue;
        for (const auto& s : kFloatSettings)
            if (key == s.key) (p.*s.field).store(std::clamp(static_cast<float>(v), s.lo, s.hi));
        for (const auto& [k, field] : kSourceSettings)
            if (key == k && v >= 0 && v < static_cast<double>(kSrcCount) && v == std::floor(v)) (p.*field).store(static_cast<int>(v));
        if (osc && key == "osc_port" && v >= 1 && v <= 65535 && v == std::floor(v)) osc->port = static_cast<int>(v);
        if (osc && key == "osc_enabled" && (v == 0 || v == 1)) osc->enabled = v == 1;
    }
}

inline void load_settings(Params& p, std::string& follow, const std::string& path, OscSettings* osc = nullptr) {
    std::ifstream f(path);
    if (f) load_settings(p, follow, f, osc);
}

inline void save_settings(const Params& p, const std::string& follow, std::ostream& out, const OscSettings& osc = {}) {
    out << "# sysonify settings; written on exit\n";
    for (const auto& s : kFloatSettings) {
        char buf[32];  // shortest text that reads back as the same float: 0.2, not 0.200000003
        const auto r = std::to_chars(buf, buf + sizeof buf, (p.*s.field).load());
        out << s.key << '=' << std::string_view(buf, r.ptr - buf) << '\n';
    }
    for (const auto& [key, field] : kSourceSettings) out << key << '=' << (p.*field).load() << '\n';
    out << "follow=" << follow << '\n';
    out << "osc_enabled=" << osc.enabled << "\nosc_host=" << osc.host << "\nosc_port=" << osc.port << '\n';
}

// Write to a temp file and rename over the old one, so a crash mid-write never leaves half a file.
// Returns false if it could not be written.
inline bool save_settings(const Params& p, const std::string& follow, const std::string& path,
                          const OscSettings& osc = {}) {
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp);
        if (!f) return false;
        save_settings(p, follow, f, osc);
        if (!f.flush()) return false;
    }
    std::filesystem::rename(tmp, path, ec);
    return !ec;
}
