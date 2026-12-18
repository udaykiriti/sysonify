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
struct IntSetting {
    const char* key;
    std::atomic<int> Params::*field;
    int lo, hi;
};
inline constexpr IntSetting kIntSettings[] = {
    {"tone_src", &Params::tone_src, 0, kSrcCount - 1},
    {"drone_src", &Params::drone_src, 0, kSrcCount - 1},
    {"scale", &Params::scale, 0, kScaleCount - 1},
    {"root", &Params::root, 0, 11},
};

// Built-in sound presets: defaults plus these overrides. They keep the key (root, scale, drone pitch).
struct PresetValue {
    const char* key;  // a kFloatSettings key; nullptr ends the list
    float v;
};
struct Preset {
    const char* name;
    PresetValue values[8];
};
inline constexpr Preset kPresets[] = {
    {"Default", {}},
    {"Calm", {{"tone_vol", 0.12f}, {"hat_vol", 0.06f}, {"tick_vol", 0.06f}, {"kick_vol", 0.12f},
              {"net_vol", 0.06f}, {"chord_vol", 0.07f}, {"hat_thresh", 40000.f}, {"tick_thresh", 4000.f}}},
    {"Busy", {{"hat_thresh", 10000.f}, {"tick_thresh", 1000.f}, {"kick_thresh", 100.f}, {"net_thresh", 8192.f},
              {"net_vol", 0.25f}}},
    {"Ambient", {{"drone_vol", 0.4f}, {"drone_gain", 8.f}, {"chord_vol", 0.25f}, {"tone_vol", 0.1f},
                 {"hat_vol", 0.02f}, {"tick_vol", 0.02f}, {"kick_vol", 0.03f}, {"net_vol", 0.03f}}},
    {"Alarm only", {{"tone_vol", 0.f}, {"drone_vol", 0.f}, {"hat_vol", 0.f}, {"tick_vol", 0.f}, {"kick_vol", 0.f},
                    {"net_vol", 0.f}, {"chord_vol", 0.f}, {"temp_vol", 0.f}}},
};
inline constexpr int kPresetCount = static_cast<int>(std::size(kPresets));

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
    for (const auto& s : kIntSettings) (p.*s.field).store((def.*s.field).load());
}

// Sound settings back to defaults, then the preset's values (clamped like a loaded file); the key stays.
inline void apply_preset(Params& p, int preset) {
    const Params def;
    for (const auto& s : kFloatSettings)
        if (s.field != &Params::drone_base_hz) (p.*s.field).store((def.*s.field).load());
    p.tone_src.store(def.tone_src.load());
    p.drone_src.store(def.drone_src.load());
    for (const auto& [key, v] : kPresets[std::clamp(preset, 0, kPresetCount - 1)].values)
        for (const auto& s : kFloatSettings)
            if (key && std::string_view(key) == s.key) (p.*s.field).store(std::clamp(v, s.lo, s.hi));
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
    bool got_root = false, got_base = false;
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
        for (const auto& s : kIntSettings)
            if (key == s.key && v >= s.lo && v <= s.hi && v == std::floor(v)) {  // a choice: out of range is ignored
                (p.*s.field).store(static_cast<int>(v));
                got_root |= s.field == &Params::root;
            }
        got_base |= key == "drone_base_hz";
        if (osc && key == "osc_port" && v >= 1 && v <= 65535 && v == std::floor(v)) osc->port = static_cast<int>(v);
        if (osc && key == "osc_enabled" && (v == 0 || v == 1)) osc->enabled = v == 1;
    }
    // The drone pitch is what sounds, so it wins; a file from before `root` existed gets the nearest note.
    if (got_base) p.root.store(nearest_note(p.drone_base_hz.load()));
    else if (got_root) p.drone_base_hz.store(static_cast<float>(root_hz(p.root.load(), p.drone_base_hz.load())));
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
    for (const auto& s : kIntSettings) out << s.key << '=' << (p.*s.field).load() << '\n';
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
