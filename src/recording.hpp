#pragma once
// Sessions: metrics recorded every 100 ms to CSV, loaded back for replay, rendered offline to WAV.
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <istream>
#include <optional>
#include <ostream>
#include <sstream>
#include <string>
#include <vector>

#include "mapping.hpp"
#include "miniaudio.h"
#include "synth.hpp"

constexpr double kStepSeconds = 0.1;  // one recorded row per sampler tick
inline constexpr const char* kCsvHeader = "t,cpu,mem,tree_cpu,tree_mem,ctxt,faults,sectors,net,temp";

inline void write_row(std::ostream& o, double t, const Metrics& m) {
    o << t << ',' << m.cpu << ',' << m.mem << ',' << m.tree_cpu << ',' << m.tree_mem << ',' << m.ctxt << ','
      << m.faults << ',' << m.sectors << ',' << m.net << ',';
    if (!std::isnan(m.temp)) o << m.temp;  // no sensor: empty cell
    o << '\n';
}

// Recordings are files a user can edit or download, so every value is checked: ratios are clamped
// to 0..1, rates must be finite, non-negative and fit a float, temperature finite and -273..1000 C.
// Fills `err` with the first bad line. Rows have 10 columns; the temp cell is empty when there was no
// sensor. Older 9-column (no temp) and 8-column (no net either) rows load with net = 0 and no temp.
inline std::optional<std::vector<Metrics>> parse_recording(std::istream& in, std::string& err) {
    std::vector<Metrics> out;
    std::string line;
    int lineno = 0;
    while (std::getline(in, line)) {
        ++lineno;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line.rfind("t,", 0) == 0) continue;  // blank or header

        double v[10] = {};
        std::istringstream ls(line);
        std::string cell;
        int n = 0;
        while (n < 10 && std::getline(ls, cell, ',')) {
            if (n == 9 && cell.empty()) {  // no temperature sensor when recorded
                v[n++] = NAN;
                continue;
            }
            try {
                std::size_t used = 0;
                v[n] = std::stod(cell, &used);
                if (used != cell.size()) throw std::invalid_argument(cell);
            } catch (...) {
                err = "line " + std::to_string(lineno) + ": not a number: '" + cell + "'";
                return std::nullopt;
            }
            const bool ok = n == 9 ? v[n] >= -273.15 && v[n] <= 1000 : v[n] >= 0 && v[n] <= FLT_MAX;  // must fit a float
            if (!std::isfinite(v[n]) || !ok) {
                err = "line " + std::to_string(lineno) + ": value out of range";
                return std::nullopt;
            }
            ++n;
        }
        if (n < 8 || std::getline(ls, cell, ',')) {
            err = "line " + std::to_string(lineno) + ": expected 10 columns (or 8-9 in old recordings)";
            return std::nullopt;
        }
        auto ratio = [](double x) { return static_cast<float>(std::min(x, 1.0)); };
        out.push_back({ratio(v[1]), ratio(v[2]), ratio(v[3]), ratio(v[4]), static_cast<float>(v[5]),
                       static_cast<float>(v[6]), static_cast<float>(v[7]), static_cast<float>(v[8]),
                       n == 10 ? static_cast<float>(v[9]) : NAN});
    }
    if (out.empty()) {
        err = "no samples in file";
        return std::nullopt;
    }
    return out;
}

inline std::optional<std::vector<Metrics>> load_recording(const std::string& path, std::string& err) {
    std::ifstream f(path);
    if (!f) {
        err = "cannot open " + path;
        return std::nullopt;
    }
    return parse_recording(f, err);
}

// `stem` + `ext`, or stem-1, stem-2, ... if taken, so a new file never overwrites an old one.
inline std::string unique_path(const std::string& stem, const std::string& ext) {
    std::string out = stem + ext;
    for (int i = 1; std::filesystem::exists(out); ++i) out = stem + "-" + std::to_string(i) + ext;
    return out;
}

// $HOME/sysonify-recordings/session-YYYYmmdd-HHMMSS.csv (directory created if needed). Two sessions
// started in the same second get -1, -2 suffixes rather than the second truncating the first.
inline std::string new_recording_path() {
    const char* home = std::getenv("HOME");
    const std::filesystem::path dir = std::filesystem::path(home ? home : ".") / "sysonify-recordings";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    char name[64];
    const std::time_t now = std::time(nullptr);
    std::strftime(name, sizeof name, "session-%Y%m%d-%H%M%S", std::localtime(&now));
    return unique_path((dir / name).string(), ".csv");
}

// foo.csv -> foo.wav (or foo-1.wav, ... if taken).
inline std::string wav_path_for(const std::string& csv) {
    return unique_path(std::filesystem::path(csv).replace_extension().string(), ".wav");
}

// Render a recording through a fresh synth with the current settings into a 48 kHz stereo float WAV.
// Returns an empty string on success, else the error. `progress` (optional) goes 0..1.
inline std::string export_wav(const std::vector<Metrics>& rec, const Params& params, const std::string& path,
                              std::atomic<float>* progress = nullptr) {
    constexpr std::uint32_t kRate = 48000, kChannels = 2;
    constexpr auto kFrames = static_cast<std::uint32_t>(kRate * kStepSeconds);

    ma_encoder_config cfg = ma_encoder_config_init(ma_encoding_format_wav, ma_format_f32, kChannels, kRate);
    ma_encoder enc;
    if (ma_encoder_init_file(path.c_str(), &cfg, &enc) != MA_SUCCESS) return "cannot write " + path;

    Synth s(params);
    s.sample_rate = kRate;
    std::vector<float> buf(kFrames * kChannels);
    std::string err;
    for (std::size_t i = 0; i < rec.size(); ++i) {
        s.last = rec[i];
        render(s, buf.data(), kFrames, kChannels);
        ma_uint64 written = 0;
        if (ma_encoder_write_pcm_frames(&enc, buf.data(), kFrames, &written) != MA_SUCCESS || written != kFrames) {
            err = "write failed (disk full?) at sample " + std::to_string(i);
            break;
        }
        if (progress) progress->store(static_cast<float>(i + 1) / rec.size());
    }
    ma_encoder_uninit(&enc);
    return err;
}
