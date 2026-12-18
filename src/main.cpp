// sysonify: hear your machine.
// A sampler thread reads metrics every 100 ms and pushes them through a lock-free ring to the audio
// callback. Sound settings are atomics the GUI writes and the audio thread reads. The audio thread
// never locks or allocates.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <vector>
#include <mutex>
#include <string>
#include <thread>

#include <GLFW/glfw3.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "cpu.hpp"
#include "events.hpp"
#include "hwmon.hpp"
#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"
#include "mapping.hpp"
#include "miniaudio.h"
#include "osc.hpp"
#include "proctree.hpp"
#include "psi.hpp"
#include "recording.hpp"
#include "replay.hpp"
#include "settings.hpp"
#include "capture.hpp"
#include "status.hpp"
#include "synth.hpp"

namespace {

#ifndef SYSONIFY_VERSION
#define SYSONIFY_VERSION "dev"
#endif
#ifndef SYSONIFY_HAS_X11
#define SYSONIFY_HAS_X11 0
#endif
constexpr bool kHasX11 = SYSONIFY_HAS_X11;

// --mute or M: render (the visualizers still see it) but send silence.
std::atomic<bool> g_mute{false};

void audio_callback(ma_device* dev, void* out, const void*, ma_uint32 frames) {
    auto& s = *static_cast<Synth*>(dev->pUserData);
    while (auto m = s.in.pop()) s.last = *m;  // keep the latest
    render(s, static_cast<float*>(out), frames, dev->playback.channels);
    if (g_mute.load(std::memory_order_relaxed)) std::fill_n(static_cast<float*>(out), frames * dev->playback.channels, 0.f);
}

// Seconds on the steady clock, for the replay clock.
double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// Command line. Everything is optional; with no arguments sysonify runs as usual.
struct Options {
    std::string screenshot;  // save the window to this PPM after `delay` seconds, then quit
    double delay = 3.0;
    int tab = 0;  // 0 monitor, 1 sound, 2 visualizer, 3 session
    bool mute = false;
    std::string follow;  // overrides the saved follow target for this run
    bool follow_set = false;
    std::string osc_host;  // --osc: send OSC to this target for this run (not saved); port 0 = not given
    int osc_port = 0;
    std::string replay;  // --replay: start replaying this recording
};

constexpr const char* kTabNames[] = {"monitor", "sound", "visualizer", "session"};

void usage() {
    std::puts("usage: sysonify [--tab monitor|sound|visualizer|session] [--follow NAME|PID] [--mute] [--version]\n"
              "                [--osc HOST:PORT] [--replay FILE.csv] [--screenshot FILE.ppm [--delay SECONDS]]\n"
              "  --osc         send metrics as OSC over UDP to HOST:PORT for this run (e.g. 127.0.0.1:57120)\n"
              "  --replay      start replaying a recording\n"
              "  --screenshot  save the window after DELAY seconds (default 3) and quit; settings are not saved");
}

// Returns false (after printing why) on a bad command line.
bool parse_options(int argc, char** argv, Options& o) {
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto value = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
        if (a == "--help" || a == "-h") {
            usage();
            std::exit(0);
        } else if (a == "--version" || a == "-V") {
            std::printf("sysonify %s\n", SYSONIFY_VERSION);
            std::exit(0);
        } else if (a == "--mute") {
            o.mute = true;
        } else if (a == "--screenshot" || a == "--delay" || a == "--tab" || a == "--follow" || a == "--osc" ||
                   a == "--replay") {
            const char* v = value();
            if (!v) {
                std::fprintf(stderr, "sysonify: %s needs a value\n", a.c_str());
                return false;
            }
            if (a == "--screenshot") {
                o.screenshot = v;
            } else if (a == "--replay") {
                o.replay = v;
            } else if (a == "--follow") {
                o.follow = v;
                o.follow_set = true;
            } else if (a == "--osc") {
                if (!parse_host_port(v, o.osc_host, o.osc_port)) {
                    std::fprintf(stderr, "sysonify: --osc wants HOST:PORT with PORT 1-65535, got '%s'\n", v);
                    return false;
                }
            } else if (a == "--delay") {
                char* end = nullptr;
                o.delay = std::strtod(v, &end);
                if (*end || !(o.delay >= 0 && o.delay < 3600)) {
                    std::fprintf(stderr, "sysonify: --delay wants seconds, got '%s'\n", v);
                    return false;
                }
            } else {
                const auto it = std::find(std::begin(kTabNames), std::end(kTabNames), std::string(v));
                if (it == std::end(kTabNames)) {
                    std::fprintf(stderr, "sysonify: unknown tab '%s'\n", v);
                    return false;
                }
                o.tab = static_cast<int>(it - std::begin(kTabNames));
            }
        } else {
            std::fprintf(stderr, "sysonify: unknown option '%s'\n", a.c_str());
            usage();
            return false;
        }
    }
    return true;
}

// One colour per signal, used for its graph everywhere.
constexpr ImU32 kColCpu = IM_COL32(255, 140, 60, 255), kColMem = IM_COL32(190, 110, 255, 255),
                kColCtxt = IM_COL32(90, 200, 255, 255), kColFaults = IM_COL32(255, 215, 80, 255),
                kColDisk = IM_COL32(255, 90, 90, 255), kColTree = IM_COL32(110, 230, 150, 255),
                kColNet = IM_COL32(120, 160, 255, 255), kColTemp = IM_COL32(255, 120, 160, 255);

// Fixed-length history for the plots; ImGui reads it as a circular buffer via values_offset.
struct History {
    static constexpr int kLen = 300;  // 30 s at 100 ms
    std::array<float, kLen> v{};
    int next = 0;
    void add(float x) {
        v[next] = x;
        next = (next + 1) % kLen;
    }
    void plot(const char* label, const char* overlay, ImU32 color, float lo = 0.f, float hi = 1.f) const {
        ImGui::PushStyleColor(ImGuiCol_PlotLines, color);
        ImGui::PlotLines(label, v.data(), kLen, next, overlay, lo, hi, ImVec2(-1, 60));
        ImGui::PopStyleColor();
    }
    // For rates with no natural maximum: scale to the largest value currently on screen.
    void plot_auto(const char* label, const char* overlay, ImU32 color) const {
        const float hi = std::max(1.f, *std::max_element(v.begin(), v.end()));
        ImGui::PushStyleColor(ImGuiCol_PlotLines, color);
        ImGui::PlotLines(label, v.data(), kLen, next, overlay, 0.f, hi * 1.1f, ImVec2(-1, 45));
        ImGui::PopStyleColor();
    }
};

void source_combo(const char* label, std::atomic<int>& src) {
    int s = src.load();
    if (ImGui::Combo(label, &s, kSourceNames, kSrcCount)) src.store(s);
}

bool slider(const char* label, std::atomic<float>& a, float lo, float hi, const char* fmt = "%.2f",
            ImGuiSliderFlags flags = 0) {
    float v = a.load();
    if (!ImGui::SliderFloat(label, &v, lo, hi, fmt, flags)) return false;
    a.store(v);
    return true;
}

// One drum's controls. `scale` converts the threshold to the display unit (sectors -> KB).
void drum_ui(const char* title, const char* id, std::atomic<float>& vol, std::atomic<float>& thresh, float now,
             const char* unit, float lo, float hi, float scale = 1.f) {
    ImGui::Text("%s: %.0f%s -> %.1f hits/s", title, now, unit, hits_per_sec(now / scale, thresh) );
    ImGui::PushID(id);
    slider("Volume", vol, 0.f, 0.5f);
    float t = thresh.load() * scale;
    char fmt[32];
    std::snprintf(fmt, sizeof fmt, "%%.0f%s", unit);
    if (ImGui::SliderFloat("Threshold", &t, lo, hi, fmt, ImGuiSliderFlags_Logarithmic)) thresh.store(t / scale);
    ImGui::PopID();
}

// Written by the sampler thread, read by the GUI thread.
struct Shared {
    std::atomic<float> cpu{0}, mem{0}, tree_cpu{0}, tree_mem{0}, ctxt{0}, faults{0}, sectors{0}, net{0}, temp{NAN};
    std::atomic<int> tree_procs{0}, ncores{0};
    std::array<std::atomic<float>, kMaxCores> cores{};
    std::atomic<bool> psi_ok{true};
    std::atomic<unsigned> seq{0};

    std::atomic<bool> record_failed{false};
    std::atomic<float> record_secs{0};
    std::atomic<int> replay_len{0};  // rows of the recording being replayed, 0 = live
    std::atomic<unsigned> osc_sent{0}, osc_errors{0};

    std::mutex mu;  // guards the fields below; the sampler is not real-time, so a mutex is fine
    std::string follow;       // process name or PID to follow; empty = off
    std::string record_path;  // non-empty = append each sample to this CSV
    std::shared_ptr<const std::vector<Metrics>> replay;  // non-null = play this instead of live metrics
    ReplayClock replay_clock;                            // which row of `replay` to play when
    std::vector<TopProc> top;                            // busiest processes in the followed tree
    OscSettings osc;                                     // OSC output target, set by the GUI
    std::string osc_error;                               // last OSC failure, from the sampler
};

// Visualizer state, GUI thread only.
struct Vis {
    static constexpr std::size_t kFft = 4096;  // ~85 ms at 48 kHz; 11.7 Hz per bin
    // 160 x 64 cells = ~41k vertices: stays under ImGui's 16-bit index limit (65535) on any GL driver.
    static constexpr int kBands = 64, kCols = 160;
    static constexpr float kLoHz = 30.f, kHiHz = 12000.f, kFloorDb = -90.f;

    const ScopeTap* tap = nullptr;
    const HitCounters* hits = nullptr;
    float sample_rate = 48000.f;

    std::vector<float> samples = std::vector<float>(kFft);
    std::vector<float> bands = std::vector<float>(kBands, kFloorDb);
    // Spectrogram: kCols columns of kBands levels, written as a ring; `col` is the next to write.
    std::vector<float> gram = std::vector<float>(kCols * kBands, kFloorDb);
    int col = 0;
    std::chrono::steady_clock::time_point next_col{};

    std::uint32_t seen_hits[3] = {0, 0, 0};
    float flash[3] = {0, 0, 0};
    std::chrono::steady_clock::time_point last_frame = std::chrono::steady_clock::now();
};

// Per-core load over the last 30 s, one column per 3 samples (their mean). 64 cores x 100 columns =
// 25.6k vertices, leaving room for the tab's graphs under ImGui's 16-bit index limit (65535).
struct CoreHeat {
    static constexpr int kCols = 100, kStep = 3;
    std::array<std::array<float, kMaxCores>, kCols> v{};
    std::array<float, kMaxCores> acc{};
    int col = 0, n = 0, ncores = 0;
    void add(const Metrics& m) {
        ncores = std::clamp(m.ncores, 0, kMaxCores);
        for (int i = 0; i < kMaxCores; ++i) acc[i] += m.cores[i];
        if (++n < kStep) return;
        for (int i = 0; i < kMaxCores; ++i) v[col][i] = acc[i] / kStep;
        acc.fill(0.f);
        n = 0;
        col = (col + 1) % kCols;
    }
};

// GUI-thread state.
struct Ui {
    Metrics m;
    CoreHeat core_heat;
    History cpu_h, mem_h, tree_cpu_h, tree_mem_h, ctxt_h, faults_h, disk_h, net_h, temp_h;
    bool alarm = false;  // same hysteresis as the synth's alarm
    Vis vis;
    bool fast = false;  // the visualizer tab is open: redraw at ~30 fps instead of 10
    int select_tab = -1;  // tab to force on the next frame (from --tab), -1 = none
    bool audio_running = true;
    unsigned seen = 0;
    char follow[64] = "";
    OscSettings osc;  // what the OSC controls show; copied to Shared when edited
    char osc_host[256] = "";
    int osc_port = 0;

    std::string recording;  // path being recorded, empty = not recording
    char file[512] = "";    // recording to replay or export
    std::string status;

    // WAV export runs on its own thread; `export_msg` is published by the release store to export_state.
    enum { kIdle, kRunning, kDone };
    std::thread export_thread;
    std::atomic<int> export_state{kIdle};
    std::atomic<float> export_progress{0};
    std::string export_msg;

    GLFWwindow* win = nullptr;
    int win_x = 0, win_y = 0, win_w = 600, win_h = 860;  // windowed geometry to restore after fullscreen
    bool show_help = false;
};

void start_recording(Shared& sh, Ui& ui) {
    ui.recording = new_recording_path();
    std::lock_guard lock(sh.mu);
    sh.record_path = ui.recording;
}

void stop_recording(Shared& sh, Ui& ui) {
    {
        std::lock_guard lock(sh.mu);
        sh.record_path.clear();
    }
    std::snprintf(ui.file, sizeof ui.file, "%s", ui.recording.c_str());
    ui.status = "Saved " + ui.recording;
    ui.recording.clear();
}

// Load a recording and start replaying it from the start. Returns the error, or "".
std::string start_replay(Shared& sh, const std::string& path) {
    std::string err;
    auto rec = load_recording(path, err);
    if (!rec) return err;
    std::lock_guard lock(sh.mu);
    sh.replay_clock.start(rec->size(), now_s());
    sh.replay = std::make_shared<const std::vector<Metrics>>(std::move(*rec));
    return "";
}

// Change the replay clock (the sampler reads it under the same lock).
template <class F>
void replay_ctl(Shared& sh, F f) {
    std::lock_guard lock(sh.mu);
    f(sh.replay_clock, now_s());
}

std::string mmss(double secs) {
    const int s = static_cast<int>(secs);
    char out[16];
    std::snprintf(out, sizeof out, "%02d:%02d", s / 60, s % 60);
    return out;
}

void replay_controls(Shared& sh) {
    ReplayClock rc;
    {
        std::lock_guard lock(sh.mu);
        rc = sh.replay_clock;
    }
    const double pos = rc.position(now_s());
    if (ImGui::Button(rc.paused() ? "Resume" : "Pause"))
        replay_ctl(sh, [](ReplayClock& c, double now) { c.set_paused(!c.paused(), now); });
    ImGui::SetItemTooltip("Pause / resume the replay (Space)");
    ImGui::SameLine();
    if (ImGui::Button("Stop replay")) {
        std::lock_guard lock(sh.mu);
        sh.replay.reset();
    }
    ImGui::SameLine();
    static constexpr double kSpeeds[] = {0.25, 0.5, 1, 2, 4, 8};
    int speed = static_cast<int>(std::find(std::begin(kSpeeds), std::end(kSpeeds), rc.speed()) - std::begin(kSpeeds));
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5);
    if (ImGui::Combo("Speed", &speed, "0.25x\0" "0.5x\0" "1x\0" "2x\0" "4x\0" "8x\0"))
        replay_ctl(sh, [&](ReplayClock& c, double now) { c.set_speed(kSpeeds[speed], now); });
    ImGui::SameLine();
    bool loop = rc.loop();
    if (ImGui::Checkbox("Loop", &loop)) replay_ctl(sh, [&](ReplayClock& c, double now) { c.set_loop(loop, now); });

    // The format has no %: ImGui shows it as is, so the slider reads "mm:ss / mm:ss".
    const std::string label = mmss(pos) + " / " + mmss(rc.total());
    auto v = static_cast<float>(pos);
    ImGui::SetNextItemWidth(-1);
    if (ImGui::SliderFloat("##position", &v, 0.f, static_cast<float>(rc.total()), label.c_str()))
        replay_ctl(sh, [&](ReplayClock& c, double now) { c.seek(v, now); });
    ImGui::SetItemTooltip("Drag to seek (Left / Right: 5 s)");
}

void session_ui(const Params& p, Shared& sh, Ui& ui) {
    if (sh.record_failed.exchange(false)) {
        ui.status = "Could not create " + ui.recording;
        ui.recording.clear();
    }
    if (ui.recording.empty()) {
        if (ImGui::Button("Record")) start_recording(sh, ui);
        ImGui::SetItemTooltip("Start recording (R)");
    } else {
        if (ImGui::Button("Stop recording")) stop_recording(sh, ui);
        ImGui::SetItemTooltip("Stop recording (R)");
        ImGui::SameLine();
        ImGui::Text("Recording: %.1f s", sh.record_secs.load());
    }

    ImGui::InputTextWithHint("##file", "path to a recording (.csv)", ui.file, sizeof ui.file);

    if (sh.replay_len > 0) {
        replay_controls(sh);
    } else if (ImGui::Button("Replay")) {
        ui.status = start_replay(sh, ui.file);
    }

    if (sh.replay_len == 0) ImGui::SameLine();
    if (ui.export_state == Ui::kRunning) {
        ImGui::ProgressBar(ui.export_progress, ImVec2(-1, 0), "Exporting WAV...");
    } else if (ImGui::Button("Export WAV")) {
        std::string err;
        if (auto rec = load_recording(ui.file, err)) {
            if (ui.export_thread.joinable()) ui.export_thread.join();
            ui.export_progress = 0;
            ui.export_state = Ui::kRunning;
            ui.export_thread = std::thread([&ui, &p, rec = std::move(*rec), wav = wav_path_for(ui.file)] {
                const auto e = export_wav(rec, p, wav, &ui.export_progress);
                ui.export_msg = e.empty() ? "Exported " + wav : e;
                ui.export_state.store(Ui::kDone, std::memory_order_release);
            });
        } else {
            ui.status = err;
        }
    }
    if (ui.export_state.load(std::memory_order_acquire) == Ui::kDone) {
        ui.export_thread.join();
        ui.status = ui.export_msg;
        ui.export_state = Ui::kIdle;
    }

    if (!ui.status.empty()) ImGui::TextWrapped("%s", ui.status.c_str());

    // Host and port apply when the field loses focus, so a half-typed name is never looked up.
    ImGui::SeparatorText("OSC output");
    bool changed = ImGui::Checkbox("Send metrics over OSC (UDP)", &ui.osc.enabled);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
    ImGui::InputTextWithHint("Host", "127.0.0.1", ui.osc_host, sizeof ui.osc_host);
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        ui.osc.host = ui.osc_host;
        changed = true;
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5);
    ImGui::InputInt("Port", &ui.osc_port, 0);
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        ui.osc_port = ui.osc.port = std::clamp(ui.osc_port, 1, 65535);
        changed = true;
    }
    std::string err;
    {
        std::lock_guard lock(sh.mu);
        if (changed) sh.osc = ui.osc;
        err = sh.osc_error;
    }
    ImGui::Text("Sent %u messages, %u errors", sh.osc_sent.load(), sh.osc_errors.load());
    if (!err.empty()) ImGui::TextWrapped("Last error: %s", err.c_str());
    ImGui::TextDisabled("/sysonify/cpu mem tree/cpu tree/mem (%%), ctxt faults (/s), disk net (KB/s), temp (C), "
                        "cores (i n, f %% each)");
}

// Colormap for the spectrogram: black -> purple -> orange -> pale yellow as t goes 0..1.
ImU32 heat(float t) {
    static constexpr float stops[4][3] = {{0.02f, 0.02f, 0.06f}, {0.45f, 0.1f, 0.55f}, {0.95f, 0.45f, 0.1f},
                                          {1.f, 0.95f, 0.65f}};
    t = std::clamp(t, 0.f, 1.f) * 3.f;
    const int i = std::min(2, static_cast<int>(t));
    const float f = t - i;
    float c[3];
    for (int k = 0; k < 3; ++k) c[k] = stops[i][k] + (stops[i + 1][k] - stops[i][k]) * f;
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c[0], c[1], c[2], 1.f));
}

void monitor_tab(const Params& p, Shared& sh, Ui& ui) {
    const Metrics& m = ui.m;
    char overlay[96];
    ImGui::SeparatorText("Machine");
    std::snprintf(overlay, sizeof overlay, "CPU %.1f%%", m.cpu * 100.0);
    ui.cpu_h.plot("##cpu", overlay, kColCpu);
    if (const CoreHeat& ch = ui.core_heat; ch.ncores > 0) {
        // Cores top to bottom, time left to right (newest on the right), heat() colour = load.
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x, h = std::clamp(ch.ncores * 6.f, 24.f, 160.f);
        const float cw = w / CoreHeat::kCols, rh = h / ch.ncores;
        for (int x = 0; x < CoreHeat::kCols; ++x) {
            const auto& c = ch.v[(ch.col + x) % CoreHeat::kCols];  // oldest first
            for (int k = 0; k < ch.ncores; ++k) {
                const ImVec2 a(p0.x + x * cw, p0.y + k * rh);
                dl->AddRectFilled(a, ImVec2(a.x + cw + 0.5f, a.y + rh + 0.5f), heat(c[k]));
            }
        }
        ImGui::Dummy(ImVec2(w, h));
        if (ImGui::IsItemHovered()) {
            const int k = std::clamp(static_cast<int>((ImGui::GetMousePos().y - p0.y) / rh), 0, ch.ncores - 1);
            ImGui::SetTooltip("Core %d: %.0f%%", k, m.cores[k] * 100.0);
        }
        ImGui::TextDisabled("%d cores, last 30 s", ch.ncores);
    }
    if (sh.psi_ok) {
        std::snprintf(overlay, sizeof overlay, "Memory stall %.1f%%", m.mem * 100.0);
        ui.mem_h.plot("##mem", overlay, kColMem);
    } else {
        ImGui::TextDisabled("Memory stall: /proc/pressure/memory unavailable");
    }
    std::snprintf(overlay, sizeof overlay, "Context switches %.0f/s", m.ctxt);
    ui.ctxt_h.plot_auto("##ctxt", overlay, kColCtxt);
    std::snprintf(overlay, sizeof overlay, "Page faults %.0f/s", m.faults);
    ui.faults_h.plot_auto("##faults", overlay, kColFaults);
    std::snprintf(overlay, sizeof overlay, "Disk %.0f KB/s", m.sectors / 2.0);
    ui.disk_h.plot_auto("##disk", overlay, kColDisk);
    std::snprintf(overlay, sizeof overlay, "Network %.0f KB/s", m.net / 1024.0);
    ui.net_h.plot_auto("##net", overlay, kColNet);
    if (std::isnan(m.temp)) {
        ImGui::TextDisabled("CPU temperature: no sensor found in /sys/class/hwmon");
    } else {
        constexpr float kLo = 20.f, kHi = 110.f;  // degrees C shown
        std::snprintf(overlay, sizeof overlay, "CPU temperature %.0f \xc2\xb0""C%s", m.temp, ui.alarm ? "  ALARM" : "");
        ui.temp_h.plot("##temp", overlay, kColTemp, kLo, kHi);
        // The alarm threshold: a dim red line across the plot area.
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax(), pad = ImGui::GetStyle().FramePadding;
        const float y = b.y - pad.y - (std::clamp(p.temp_alarm.load(), kLo, kHi) - kLo) / (kHi - kLo) * (b.y - a.y - 2 * pad.y);
        ImGui::GetWindowDrawList()->AddLine(ImVec2(a.x + pad.x, y), ImVec2(b.x - pad.x, y), IM_COL32(255, 80, 80, 160));
    }

    ImGui::SeparatorText("Follow a process tree");
    if (ImGui::InputTextWithHint("##follow", "process name (e.g. ninja) or PID", ui.follow, sizeof ui.follow)) {
        std::lock_guard lock(sh.mu);
        sh.follow = ui.follow;
    }
    if (!ui.follow[0]) return;
    const int n = sh.tree_procs;
    if (sh.replay_len > 0) ImGui::TextDisabled("Replaying a recording; the graphs below are from it.");
    else if (n == 0) ImGui::TextDisabled("No matching process running; waiting for one to start.");
    else ImGui::Text("%d process%s", n, n == 1 ? "" : "es");
    std::snprintf(overlay, sizeof overlay, "Followed CPU %.1f%% of machine", m.tree_cpu * 100.0);
    ui.tree_cpu_h.plot("##tcpu", overlay, kColTree);
    std::snprintf(overlay, sizeof overlay, "Followed RAM %.1f%%", m.tree_mem * 100.0);
    ui.tree_mem_h.plot("##tmem", overlay, kColTree);

    std::vector<TopProc> top;
    {
        std::lock_guard lock(sh.mu);
        top = sh.top;
    }
    if (top.empty() || sh.replay_len > 0) return;
    if (ImGui::BeginTable("top", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV)) {
        ImGui::TableSetupColumn("PID", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("Process");
        ImGui::TableSetupColumn("CPU", ImGuiTableColumnFlags_WidthFixed, 140.f);
        ImGui::TableSetupColumn("RAM", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableHeadersRow();
        for (const auto& t : top) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::Text("%d", t.pid);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(t.comm.c_str());
            ImGui::TableNextColumn();
            char pct[16];
            std::snprintf(pct, sizeof pct, "%.0f%%", t.cpu * 100.0);  // like top: 200% = two cores
            ImGui::ProgressBar(static_cast<float>(std::min(1.0, t.cpu)), ImVec2(-1, 0), pct);
            ImGui::TableNextColumn();
            ImGui::Text("%.0f MB", t.rss_mb);
        }
        ImGui::EndTable();
    }
}

void no_audio_banner(bool audio_running) {
    if (audio_running) return;
    ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 170, 90, 255));
    ImGui::TextWrapped("No audio output: sysonify is running silently. Check that PipeWire or PulseAudio is "
                       "running, then restart sysonify.");
    ImGui::PopStyleColor();
}

void sound_tab(Params& p, const Metrics& m, bool audio_running) {
    no_audio_banner(audio_running);
    bool mute = g_mute.load();
    if (ImGui::Checkbox("Mute", &mute)) g_mute.store(mute);
    ImGui::SetItemTooltip("Mute or unmute (M)");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
    if (ImGui::BeginCombo("Preset", "Choose...")) {
        for (int i = 0; i < kPresetCount; ++i)
            if (ImGui::Selectable(kPresets[i].name)) apply_preset(p, i);
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("Sets volumes, sources and thresholds; keeps the key");

    ImGui::SeparatorText("Key");
    int root = p.root.load();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 4);
    if (ImGui::Combo("Root", &root, kNoteNames, 12)) {
        p.root.store(root);
        p.drone_base_hz.store(static_cast<float>(root_hz(root, p.drone_base_hz.load())));
    }
    ImGui::SameLine();
    int scale = p.scale.load();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
    if (ImGui::Combo("Scale", &scale, [](void*, int i) { return kScales[i].name; }, nullptr, kScaleCount))
        p.scale.store(scale);
    ImGui::TextDisabled("The drone plays the root; the core chord and the warmth voice follow the scale.");
    ImGui::SeparatorText("Tone");
    source_combo("Source##tone", p.tone_src);
    slider("Volume##tone", p.tone_vol, 0.f, 0.5f);
    slider("Base Hz##tone", p.tone_base_hz, 40.f, 880.f, "%.0f Hz", ImGuiSliderFlags_Logarithmic);
    slider("Range##tone", p.tone_octaves, 0.f, 5.f, "%.1f octaves");
    ImGui::Text("Now: %.0f Hz", tone_hz(p.tone_base_hz, p.tone_octaves, metric(m, p.tone_src)));

    ImGui::SeparatorText("Drone");
    source_combo("Source##drone", p.drone_src);
    slider("Volume##drone", p.drone_vol, 0.f, 0.5f);
    if (slider("Base Hz##drone", p.drone_base_hz, 30.f, 220.f, "%.1f Hz", ImGuiSliderFlags_Logarithmic))
        p.root.store(nearest_note(p.drone_base_hz.load()));
    slider("Sensitivity##drone", p.drone_gain, 1.f, 50.f, "x%.1f", ImGuiSliderFlags_Logarithmic);
    ImGui::ProgressBar(static_cast<float>(drone_level(p.drone_gain, metric(m, p.drone_src))), ImVec2(-1, 0),
                       "intensity");

    ImGui::SeparatorText("Core chord");
    slider("Volume##chord", p.chord_vol, 0.f, 0.5f);
    ImGui::TextDisabled("Each CPU core (%d here) plays a note of the scale in the drone's key, louder as it gets busier.",
                        m.ncores);

    ImGui::SeparatorText("Percussion");
    ImGui::TextDisabled("Silent below the threshold; each doubling above it adds 4 hits/s.");
    drum_ui("Hi-hat: context switches", "##hat", p.hat_vol, p.hat_thresh, m.ctxt, "/s", 100.f, 1e6f);
    drum_ui("Tick: page faults", "##tick", p.tick_vol, p.tick_thresh, m.faults, "/s", 100.f, 1e6f);
    drum_ui("Kick: disk I/O", "##kick", p.kick_vol, p.kick_thresh, m.sectors / 2.f, " KB/s", 1.f, 1e5f, 0.5f);
    drum_ui("Rain: network", "##net", p.net_vol, p.net_thresh, m.net / 1024.f, " KB/s", 1.f, 1e6f, 1.f / 1024);
    slider("Stereo width", p.drum_width, 0.f, 1.f);
    ImGui::TextDisabled("Hi-hat to the right, tick to the left, kick in the centre; chord notes and rain spread across.");

    ImGui::SeparatorText("CPU temperature");
    if (std::isnan(m.temp)) ImGui::TextDisabled("No CPU temperature sensor found: these voices stay silent.");
    else ImGui::Text("Now: %.0f \xc2\xb0""C -> warmth %.0f%%", m.temp, warmth(m.temp) * 100.0);
    slider("Warmth volume", p.temp_vol, 0.f, 0.5f);
    slider("Alarm volume", p.alarm_vol, 0.f, 0.5f);
    slider("Alarm at", p.temp_alarm, 50.f, 110.f, "%.0f \xc2\xb0""C");
    ImGui::TextDisabled("Warmth fades in from 40 \xc2\xb0""C and is full at 95 \xc2\xb0""C. Above the alarm "
                        "temperature a chime sounds every 2 s until it drops 3 \xc2\xb0""C below.");

    ImGui::Spacing();
    if (ImGui::Button("Reset sound settings")) reset_settings(p);
    ImGui::SetItemTooltip("Default preset, and the key back to A major pentatonic");
}

void visualizer_tab(Vis& v) {
    const auto now = std::chrono::steady_clock::now();
    const float dt = std::chrono::duration<float>(now - v.last_frame).count();
    v.last_frame = now;

    v.tap->latest(v.samples.data(), Vis::kFft);
    v.bands = band_levels(spectrum_db(v.samples.data(), Vis::kFft), v.sample_rate, Vis::kFft, Vis::kBands,
                          Vis::kLoHz, Vis::kHiHz);
    // One spectrogram column every 75 ms whatever the frame rate, so its time axis is fixed (12 s wide).
    if (now >= v.next_col) {
        v.next_col = now + std::chrono::milliseconds(75);
        std::copy(v.bands.begin(), v.bands.end(), v.gram.begin() + v.col * Vis::kBands);
        v.col = (v.col + 1) % Vis::kCols;
    }

    // Drum lights: flash on a new hit, fade over ~150 ms.
    const std::uint32_t counts[3] = {v.hits->hat.load(), v.hits->tick.load(), v.hits->kick.load()};
    static constexpr const char* names[3] = {"hi-hat", "tick", "kick"};
    static constexpr ImVec4 colors[3] = {{0.6f, 0.85f, 1.f, 1.f}, {1.f, 0.85f, 0.3f, 1.f}, {1.f, 0.35f, 0.3f, 1.f}};
    ImGui::SeparatorText("Drums");
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (int i = 0; i < 3; ++i) {
        if (counts[i] != v.seen_hits[i]) v.flash[i] = 1.f;
        v.seen_hits[i] = counts[i];
        v.flash[i] = std::max(0.f, v.flash[i] - dt / 0.15f);
        if (i) ImGui::SameLine(0, 30);
        const ImVec2 c = ImGui::GetCursorScreenPos();
        ImVec4 col = colors[i];
        col.w = 0.15f + 0.85f * v.flash[i];
        dl->AddCircleFilled(ImVec2(c.x + 12, c.y + 12), 11.f, ImGui::ColorConvertFloat4ToU32(col));
        ImGui::Dummy(ImVec2(26, 24));
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(names[i]);
    }

    // Oscilloscope, triggered on a rising zero crossing so a steady tone stands still.
    ImGui::SeparatorText("Waveform");
    constexpr int kShow = 1024;
    int start = 0;
    for (int i = 1; i < static_cast<int>(Vis::kFft) - kShow; ++i)
        if (v.samples[i - 1] < 0.f && v.samples[i] >= 0.f) {
            start = i;
            break;
        }
    ImGui::PushStyleColor(ImGuiCol_PlotLines, IM_COL32(110, 230, 150, 255));
    ImGui::PlotLines("##scope", v.samples.data() + start, kShow, 0, nullptr, -1.f, 1.f, ImVec2(-1, 110));
    ImGui::PopStyleColor();

    // Spectrum bars, log frequency, kFloorDb..0 dB.
    ImGui::SeparatorText("Spectrum (30 Hz - 12 kHz)");
    std::vector<float> lvl(Vis::kBands);
    for (int b = 0; b < Vis::kBands; ++b) lvl[b] = std::clamp(1.f - v.bands[b] / Vis::kFloorDb, 0.f, 1.f);
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, IM_COL32(255, 140, 60, 255));
    ImGui::PlotHistogram("##spec", lvl.data(), Vis::kBands, 0, nullptr, 0.f, 1.f, ImVec2(-1, 110));
    ImGui::PopStyleColor();

    // Spectrogram: time left to right (newest on the right), frequency bottom to top.
    ImGui::SeparatorText("Spectrogram (last 12 s)");
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x, h = 180.f;
    const float cw = w / Vis::kCols, bh = h / Vis::kBands;
    for (int x = 0; x < Vis::kCols; ++x) {
        const int c = (v.col + x) % Vis::kCols;  // oldest first
        for (int b = 0; b < Vis::kBands; ++b) {
            const float t = 1.f - v.gram[c * Vis::kBands + b] / Vis::kFloorDb;
            const ImVec2 a(p0.x + x * cw, p0.y + h - (b + 1) * bh);
            dl->AddRectFilled(a, ImVec2(a.x + cw + 0.5f, a.y + bh + 0.5f), heat(t));
        }
    }
    ImGui::Dummy(ImVec2(w, h));
}

// F11: GLFW switches the window to the primary monitor's mode and back.
void toggle_fullscreen(Ui& ui) {
    if (glfwGetWindowMonitor(ui.win)) {
        glfwSetWindowMonitor(ui.win, nullptr, ui.win_x, ui.win_y, ui.win_w, ui.win_h, 0);
        return;
    }
    GLFWmonitor* mon = glfwGetPrimaryMonitor();
    const GLFWvidmode* mode = mon ? glfwGetVideoMode(mon) : nullptr;
    if (!mode) return;
    if (glfwGetPlatform() != GLFW_PLATFORM_WAYLAND) glfwGetWindowPos(ui.win, &ui.win_x, &ui.win_y);  // Wayland has none
    glfwGetWindowSize(ui.win, &ui.win_w, &ui.win_h);
    glfwSetWindowMonitor(ui.win, mon, 0, 0, mode->width, mode->height, mode->refreshRate);
}

constexpr const char* kShortcuts[][2] = {
    {"M", "Mute / unmute"},       {"R", "Start / stop recording"}, {"1 - 4", "Monitor, Sound, Visualizer, Session tab"},
    {"F11", "Fullscreen"},        {"? or F1", "This help"},
    {"Space", "Pause / resume replay"}, {"Left / Right", "Replay: seek -/+ 5 s"},
};

// Single keys, so they are off while a text field is being typed in (io.WantTextInput). Not
// WantCaptureKeyboard: our one full-window ImGui window always has focus, so that is nearly always true.
void shortcuts(Shared& sh, Ui& ui) {
    const ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput || io.KeyCtrl || io.KeyAlt || io.KeySuper) return;
    auto pressed = [](ImGuiKey k) { return ImGui::IsKeyPressed(k, false); };
    if (pressed(ImGuiKey_M)) g_mute.store(!g_mute.load());
    if (pressed(ImGuiKey_R)) {
        if (ui.recording.empty()) start_recording(sh, ui);
        else stop_recording(sh, ui);
    }
    for (int t = 0; t < 4; ++t)
        if (pressed(static_cast<ImGuiKey>(ImGuiKey_1 + t)) || pressed(static_cast<ImGuiKey>(ImGuiKey_Keypad1 + t)))
            ui.select_tab = t;
    if (pressed(ImGuiKey_F11)) toggle_fullscreen(ui);
    if (sh.replay_len > 0) {
        if (pressed(ImGuiKey_Space)) replay_ctl(sh, [](ReplayClock& c, double now) { c.set_paused(!c.paused(), now); });
        const int seek = ImGui::IsKeyPressed(ImGuiKey_RightArrow) - ImGui::IsKeyPressed(ImGuiKey_LeftArrow);  // repeats
        if (seek) replay_ctl(sh, [&](ReplayClock& c, double now) { c.seek(c.position(now) + 5.0 * seek, now); });
    }
    bool help = pressed(ImGuiKey_F1);
    for (const ImWchar c : io.InputQueueCharacters) help |= c == '?';  // the character, whatever the layout
    if (help) ui.show_help = true;
}

void help_popup(Ui& ui) {
    if (ui.show_help) ImGui::OpenPopup("Keyboard shortcuts");
    ui.show_help = false;
    if (!ImGui::BeginPopupModal("Keyboard shortcuts", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    if (ImGui::BeginTable("keys", 2, ImGuiTableFlags_SizingFixedFit)) {
        for (const auto& [key, what] : kShortcuts) {
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(key);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(what);
        }
        ImGui::EndTable();
    }
    ImGui::TextDisabled("Off while typing in a text field.");
    if (ImGui::Button("Close") || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void draw_ui(Params& p, Shared& sh, Ui& ui) {
    shortcuts(sh, ui);
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("sysonify", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);  // keeps the scrollbar

    ui.fast = false;
    // --tab: select the requested tab on the first frame only, then let clicks decide.
    auto flags = [&](int tab) { return ui.select_tab == tab ? ImGuiTabItemFlags_SetSelected : 0; };
    if (ImGui::BeginTabBar("tabs")) {
        const bool open0 = ImGui::BeginTabItem("Monitor", nullptr, flags(0));
        ImGui::SetItemTooltip("Monitor (%d); ? for all shortcuts", 1);
        if (open0) {
            monitor_tab(p, sh, ui);
            ImGui::EndTabItem();
        }
        const bool open1 = ImGui::BeginTabItem("Sound", nullptr, flags(1));
        ImGui::SetItemTooltip("Sound (%d); ? for all shortcuts", 2);
        if (open1) {
            sound_tab(p, ui.m, ui.audio_running);
            ImGui::EndTabItem();
        }
        const bool open2 = ImGui::BeginTabItem("Visualizer", nullptr, flags(2));
        ImGui::SetItemTooltip("Visualizer (%d); ? for all shortcuts", 3);
        if (open2) {
            ui.fast = true;
            no_audio_banner(ui.audio_running);
            visualizer_tab(ui.vis);
            ImGui::EndTabItem();
        }
        const bool open3 = ImGui::BeginTabItem("Session", nullptr, flags(3));
        ImGui::SetItemTooltip("Session (%d); ? for all shortcuts", 4);
        if (open3) {
            session_ui(p, sh, ui);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ui.select_tab = -1;
    help_popup(ui);
    ImGui::End();
}

// Dark theme with the spectrogram's purple/orange as accents, rounded controls, and a real UI font
// when one is installed (ImGui's built-in bitmap font otherwise).
void apply_theme() {
    ImGuiStyle& st = ImGui::GetStyle();
    ImGui::StyleColorsDark(&st);
    st.WindowPadding = ImVec2(12, 10);
    st.FramePadding = ImVec2(8, 4);
    st.ItemSpacing = ImVec2(8, 6);
    st.FrameRounding = st.GrabRounding = st.TabRounding = st.ChildRounding = st.PopupRounding = 5.f;
    st.WindowRounding = 0.f;
    st.GrabMinSize = 12.f;
    st.SeparatorTextBorderSize = 2.f;

    ImVec4* c = st.Colors;
    const ImVec4 bg(0.07f, 0.07f, 0.10f, 1.f), panel(0.12f, 0.11f, 0.17f, 1.f);
    const ImVec4 purple(0.45f, 0.20f, 0.65f, 1.f), purple_hi(0.58f, 0.30f, 0.80f, 1.f);
    const ImVec4 orange(1.f, 0.55f, 0.24f, 1.f);
    c[ImGuiCol_WindowBg] = bg;
    c[ImGuiCol_FrameBg] = panel;
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.18f, 0.15f, 0.25f, 1.f);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.22f, 0.17f, 0.31f, 1.f);
    c[ImGuiCol_Tab] = panel;
    c[ImGuiCol_TabHovered] = purple_hi;
    c[ImGuiCol_TabSelected] = purple;
    c[ImGuiCol_TabSelectedOverline] = orange;
    c[ImGuiCol_Button] = purple;
    c[ImGuiCol_ButtonHovered] = purple_hi;
    c[ImGuiCol_ButtonActive] = orange;
    c[ImGuiCol_SliderGrab] = orange;
    c[ImGuiCol_SliderGrabActive] = ImVec4(1.f, 0.75f, 0.4f, 1.f);
    c[ImGuiCol_CheckMark] = orange;
    c[ImGuiCol_Header] = purple;
    c[ImGuiCol_HeaderHovered] = purple_hi;
    c[ImGuiCol_Separator] = ImVec4(0.30f, 0.22f, 0.42f, 1.f);
    c[ImGuiCol_PlotHistogram] = orange;
    c[ImGuiCol_TableRowBgAlt] = ImVec4(1.f, 1.f, 1.f, 0.03f);
    c[ImGuiCol_Text] = ImVec4(0.92f, 0.90f, 0.96f, 1.f);
    c[ImGuiCol_TextDisabled] = ImVec4(0.55f, 0.52f, 0.62f, 1.f);

    // Common locations across distros; the first that exists wins.
    static constexpr const char* fonts[] = {
        "/usr/share/fonts/truetype/NotoSans-Regular.ttf",           // openSUSE
        "/usr/share/fonts/noto/NotoSans-Regular.ttf",               // Arch
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",      // Debian/Ubuntu
        "/usr/share/fonts/google-noto/NotoSans-Regular.ttf",        // Fedora
        "/usr/share/fonts/truetype/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
    };
    for (const char* f : fonts) {
        std::error_code ec;
        if (std::filesystem::exists(f, ec) && ImGui::GetIO().Fonts->AddFontFromFileTTF(f, 16.f)) break;
    }
}

// Ctrl+C / kill: leave the main loop so recordings close and settings save. Only sets a flag
// (async-signal-safe); the loop wakes at least every 100 ms to see it.
std::atomic<bool> g_quit{false};
static_assert(std::atomic<bool>::is_always_lock_free);
extern "C" void on_signal(int) { g_quit.store(true); }

}  // namespace

int main(int argc, char** argv) {
    Options opt;
    if (!parse_options(argc, argv, opt)) return 2;
    g_mute = opt.mute;
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    Params params;
    Synth synth(params);
    static ScopeTap tap;  // static: 32 KB of atomics, and it must outlive the audio device
    synth.tap = &tap;

    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.format = ma_format_f32;
    cfg.playback.channels = 2;
    cfg.sampleRate = 48000;
    cfg.dataCallback = audio_callback;
    cfg.pUserData = &synth;

    // No audio device (headless box, broken PipeWire) is not fatal: everything else still works,
    // and the Sound and Visualizer tabs say why they are silent.
    ma_device dev;
    const bool audio_ok = ma_device_init(nullptr, &cfg, &dev) == MA_SUCCESS;
    if (audio_ok) {
        synth.sample_rate = dev.sampleRate;
    } else {
        std::fprintf(stderr, "sysonify: no audio output device; running without sound\n");
    }
    auto close_audio = [&] {
        if (audio_ok) ma_device_uninit(&dev);
    };

    glfwSetErrorCallback([](int code, const char* msg) { std::fprintf(stderr, "sysonify: GLFW %d: %s\n", code, msg); });
    if (!glfwInit()) {
        std::fprintf(stderr, "sysonify: could not start the window system. sysonify needs a Wayland session%s.\n",
                     kHasX11 ? " or an X11 display" : "");
        close_audio();
        return 1;
    }
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);
    glfwWindowHintString(GLFW_WAYLAND_APP_ID, "sysonify");  // matches sysonify.desktop: launcher icon + name
    glfwWindowHintString(GLFW_X11_CLASS_NAME, "sysonify");
    GLFWwindow* win = glfwCreateWindow(600, 860, "sysonify", nullptr, nullptr);
    if (!win) {
        std::fprintf(stderr, "sysonify: could not create a window\n");
        glfwTerminate();
        close_audio();
        return 1;
    }
    glfwMakeContextCurrent(win);
    glfwSwapInterval(1);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    apply_theme();
    ImGui_ImplGlfw_InitForOpenGL(win, true);
    ImGui_ImplOpenGL3_Init("#version 130");

    const bool started = audio_ok && ma_device_start(&dev) == MA_SUCCESS;
    if (audio_ok && !started) std::fprintf(stderr, "sysonify: could not start the audio device\n");
    // With no sound server, miniaudio quietly falls back to its null backend: a fake device that keeps
    // time (so the visualizers still run) but plays nothing. Say so instead of looking broken.
    const bool null_backend = audio_ok && ma_device_get_context(&dev)->backend == ma_backend_null;
    if (null_backend) std::fprintf(stderr, "sysonify: no sound server found; running silently (visuals only)\n");
    const bool audio_running = started && !null_backend;

    // Sampling runs on its own thread: on Wayland, glfwSwapBuffers can block while the window is
    // hidden, and the sound must keep following the machine regardless.
    Shared sh;
    const std::string settings_file = settings_path();
    OscSettings saved_osc;
    load_settings(params, sh.follow, settings_file, &saved_osc);
    if (opt.follow_set) sh.follow = opt.follow;
    sh.osc = opt.osc_port ? OscSettings{true, opt.osc_host, opt.osc_port} : saved_osc;
    std::atomic<bool> running{true};
    // Live numbers in the terminal too, but only on a terminal: piped or logged output stays clean.
    const bool tty = isatty(STDOUT_FILENO);
    std::thread sampler([&] {
        CpuSampler cpu;
        MemPressureSampler psi;
        TreeSampler tree;
        EventSampler events;
        const TempSampler temp;
        std::ofstream rec;
        std::string rec_path;
        std::size_t rec_rows = 0;
        std::shared_ptr<const std::vector<Metrics>> replay;
        OscSender osc;
        OscStats osc_st;
        std::string osc_host;  // target the socket was opened for; port 0 = none
        int osc_port = 0;
        while (running.load()) {
            Metrics s;
            cpu.sample(s);
            const auto p = psi.sample();
            s.mem = p ? static_cast<float>(*p) : 0.f;

            std::string follow, want_rec;
            std::size_t replay_row = 0;
            OscSettings want_osc;
            {
                std::lock_guard lock(sh.mu);
                want_osc = sh.osc;
                sh.osc_error = osc_st.last_error;
                follow = sh.follow;
                want_rec = sh.record_path;
                const double now = now_s();
                if (sh.replay && sh.replay_clock.ended(now)) sh.replay.reset();  // played to the end
                replay = sh.replay;
                replay_row = sh.replay_clock.row(now);  // paused: the same row every tick, so the sound holds
            }
            TreeSample t;
            if (!follow.empty()) t = tree.sample(follow);  // scans /proc, so only when following

            s.tree_cpu = static_cast<float>(t.cpu);
            s.tree_mem = static_cast<float>(t.mem);
            const auto ev = events.sample();
            s.ctxt = static_cast<float>(ev.ctxt);
            s.faults = static_cast<float>(ev.faults);
            s.sectors = static_cast<float>(ev.sectors);
            s.net = static_cast<float>(ev.net);
            s.temp = temp.sample();

            // Replay: play recorded samples instead of live ones. Live sampling above keeps running so
            // the counters' deltas stay fresh for when replay ends.
            if (replay) s = (*replay)[replay_row];
            sh.replay_len = replay ? static_cast<int>(replay->size()) : 0;

            if (want_rec != rec_path) {
                rec.close();
                rec_path = want_rec;
                rec_rows = 0;
                if (!rec_path.empty()) {
                    rec.open(rec_path);
                    if (rec) {
                        rec << kCsvHeader << '\n';
                    } else {
                        sh.record_failed = true;
                        std::lock_guard lock(sh.mu);
                        sh.record_path.clear();
                    }
                }
            }
            if (rec.is_open()) {
                write_row(rec, static_cast<double>(rec_rows) * kStepSeconds, s);
                if (++rec_rows % 10 == 0) rec.flush();  // a crash loses at most ~1 s of the session
                sh.record_secs = static_cast<float>(rec_rows * kStepSeconds);
            }

            synth.in.push(s);  // if full, drop: the next sample supersedes it

            // OSC: resolve only when the target changes (or output is switched back on), never per sample.
            if (!want_osc.enabled) {
                osc.close();
                osc_port = 0;
            } else if (want_osc.host != osc_host || want_osc.port != osc_port) {
                osc_host = want_osc.host;
                osc_port = want_osc.port;
                if (auto e = osc.open(osc_host, osc_port); !e.empty()) {
                    ++osc_st.errors;
                    osc_st.last_error = std::move(e);
                }
            }
            if (osc.is_open()) osc_send_metrics(osc, s, !follow.empty(), osc_st);
            sh.osc_sent = osc_st.sent;
            sh.osc_errors = osc_st.errors;
            sh.cpu = s.cpu;
            sh.mem = s.mem;
            sh.tree_cpu = s.tree_cpu;
            sh.tree_mem = s.tree_mem;
            sh.ctxt = s.ctxt;
            sh.faults = s.faults;
            sh.sectors = s.sectors;
            sh.net = s.net;
            sh.temp = s.temp;
            sh.ncores = s.ncores;
            for (int i = 0; i < kMaxCores; ++i) sh.cores[i] = s.cores[i];
            sh.tree_procs = t.procs;
            if (!follow.empty()) {
                std::lock_guard lock(sh.mu);
                sh.top = std::move(t.top);
            }
            sh.psi_ok = p.has_value();
            sh.seq.fetch_add(1, std::memory_order_release);

            if (tty) {
                StatusInfo st;
                st.m = s;
                st.tone_hz = tone_hz(params.tone_base_hz, params.tone_octaves, metric(s, params.tone_src));
                st.psi_ok = p.has_value();
                st.following = !follow.empty();
                st.tree_procs = t.procs;
                st.recording = rec.is_open();
                st.replaying = replay != nullptr;
                winsize ws{};
                const int cols = ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 ? ws.ws_col : 0;  // re-read: resizes
                // \x1b[K clears leftovers of a longer line
                std::printf("\r%s\x1b[K", fit_width(format_status(st), cols).c_str());
                std::fflush(stdout);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    });

    Ui ui;
    ui.vis.tap = &tap;
    ui.vis.hits = &synth.hits;
    ui.vis.sample_rate = static_cast<float>(synth.sample_rate);
    ui.audio_running = audio_running;
    std::snprintf(ui.follow, sizeof ui.follow, "%s", sh.follow.c_str());
    ui.osc = sh.osc;
    std::snprintf(ui.osc_host, sizeof ui.osc_host, "%s", ui.osc.host.c_str());
    ui.osc_port = ui.osc.port;
    ui.select_tab = opt.tab;
    if (!opt.replay.empty()) {
        std::snprintf(ui.file, sizeof ui.file, "%s", opt.replay.c_str());
        ui.status = start_replay(sh, opt.replay);
        if (!ui.status.empty()) std::fprintf(stderr, "sysonify: --replay: %s\n", ui.status.c_str());
    }
    ui.win = win;
    const auto shot_at = std::chrono::steady_clock::now() + std::chrono::duration<double>(opt.delay);
    int exit_code = 0;
    while (!glfwWindowShouldClose(win) && !g_quit.load()) {
        // Redraw on input, or every 100 ms to show new samples (~30 fps while the visualizer is open).
        // Polling at vsync burned CPU for nothing.
        glfwWaitEventsTimeout(ui.fast ? 1.0 / 30 : 0.1);

        if (const auto seq = sh.seq.load(std::memory_order_acquire); seq != ui.seen) {
            ui.seen = seq;
            ui.m = {sh.cpu, sh.mem, sh.tree_cpu, sh.tree_mem, sh.ctxt, sh.faults, sh.sectors, sh.net, sh.temp};
            ui.m.ncores = sh.ncores;
            for (int i = 0; i < kMaxCores; ++i) ui.m.cores[i] = sh.cores[i];
            ui.core_heat.add(ui.m);
            ui.cpu_h.add(ui.m.cpu);
            ui.mem_h.add(ui.m.mem);
            ui.tree_cpu_h.add(ui.m.tree_cpu);
            ui.tree_mem_h.add(ui.m.tree_mem);
            ui.ctxt_h.add(ui.m.ctxt);
            ui.faults_h.add(ui.m.faults);
            ui.disk_h.add(ui.m.sectors / 2.f);
            ui.net_h.add(ui.m.net / 1024.f);
            ui.temp_h.add(std::isnan(ui.m.temp) ? 0.f : ui.m.temp);  // below the plot's floor: drawn at the bottom
            ui.alarm = alarm_on(ui.alarm, ui.m.temp, params.temp_alarm);
        }

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();
        draw_ui(params, sh, ui);
        ImGui::Render();

        int w, h;
        glfwGetFramebufferSize(win, &w, &h);
        glViewport(0, 0, w, h);
        glClearColor(0.08f, 0.08f, 0.1f, 1.f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

        // --screenshot: read the finished frame before it is swapped away, then quit.
        if (!opt.screenshot.empty() && std::chrono::steady_clock::now() >= shot_at) {
            std::vector<std::uint8_t> rgb(static_cast<std::size_t>(w) * h * 3);
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, rgb.data());
            if (write_ppm(opt.screenshot, w, h, rgb)) {
                std::fprintf(stderr, "sysonify: saved %dx%d screenshot to %s\n", w, h, opt.screenshot.c_str());
            } else {
                std::fprintf(stderr, "sysonify: could not write %s\n", opt.screenshot.c_str());
                exit_code = 1;
            }
            g_quit = true;
        }
        glfwSwapBuffers(win);
    }

    running = false;
    sampler.join();  // closes and flushes an open recording
    if (tty) std::printf("\n");
    // An --osc target is for this run only: keep the saved one.
    if (opt.screenshot.empty() && !save_settings(params, ui.follow, settings_file, opt.osc_port ? saved_osc : ui.osc))
        std::fprintf(stderr, "sysonify: could not save settings to %s\n", settings_file.c_str());
    if (ui.export_thread.joinable()) ui.export_thread.join();  // it reads `params`, so finish first
    close_audio();  // stop audio before tearing down anything it could touch
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(win);
    glfwTerminate();
    return exit_code;
}
