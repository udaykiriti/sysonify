// Self-check for saving, loading, validating and resetting settings.
#include <cassert>
#include <sstream>
#include <unistd.h>

#include "settings.hpp"

int main() {
    // Round trip.
    Params a;
    a.tone_vol = 0.33f;
    a.kick_thresh = 1234.f;
    a.drone_src = kSrcTreeCpu;
    a.chord_vol = 0.07f;
    a.net_vol = 0.21f;
    a.net_thresh = 5e5f;
    a.temp_vol = 0.11f;
    a.alarm_vol = 0.42f;
    a.temp_alarm = 77.f;
    std::stringstream ss;
    save_settings(a, "ninja", ss);
    Params b;
    std::string follow;
    load_settings(b, follow, ss);
    assert(b.tone_vol == 0.33f && b.kick_thresh == 1234.f && b.drone_src == kSrcTreeCpu && b.chord_vol == 0.07f && follow == "ninja");
    assert(b.net_vol == 0.21f && b.net_thresh == 5e5f);
    assert(b.temp_vol == 0.11f && b.alarm_vol == 0.42f && b.temp_alarm == 77.f);

    // Hand-edited or corrupt files: clamp to ranges, skip garbage, keep current values.
    Params c;
    std::string f2 = "keep";
    std::stringstream bad(
        "tone_vol=99\n"          // clamped to 0.5
        "tone_base_hz=nan\n"     // ignored
        "drone_gain=12abc\n"     // ignored: trailing junk
        "tone_src=7\n"           // ignored: no such source
        "drone_src=1.5\n"        // ignored: not an integer
        "unknown=3\n"            // ignored
        "no equals sign\n"
        "# tone_octaves=1\n"     // comment
        "chord_vol=-3\n"        // clamped to 0
        "net_thresh=1\n"        // clamped to 1 KB/s
        "temp_alarm=500\n"      // clamped to 110 C
        "alarm_vol=-1\n"        // clamped to 0
        "temp_vol=nan\n"        // ignored
        "hat_vol=0.05\r\n");     // CRLF ok
    load_settings(c, f2, bad);
    const Params def;
    assert(c.tone_vol == 0.5f);
    assert(c.tone_base_hz == def.tone_base_hz.load());
    assert(c.drone_gain == def.drone_gain.load());
    assert(c.tone_src == def.tone_src.load() && c.drone_src == def.drone_src.load());
    assert(c.tone_octaves == def.tone_octaves.load());
    assert(c.hat_vol == 0.05f && c.chord_vol == 0.f && c.net_thresh == 1024.f);
    assert(c.temp_alarm == 110.f && c.alarm_vol == 0.f && c.temp_vol == def.temp_vol.load());
    assert(f2 == "keep");

    // Over-long follow value is cut to what the GUI box holds.
    std::stringstream lng("follow=" + std::string(200, 'x') + "\n");
    load_settings(c, f2, lng);
    assert(f2.size() == 63);

    // OSC target: round trip, and bad values keep the current ones.
    OscSettings o{true, "synth.local", 9000}, o2;
    std::stringstream os;
    save_settings(a, "", os, o);
    load_settings(c, f2, os, &o2);
    assert(o2 == o);
    std::stringstream obad("osc_port=0\nosc_port=70000\nosc_port=12.5\nosc_enabled=2\nosc_host=\n");
    load_settings(c, f2, obad, &o2);
    assert(o2 == o);
    assert(OscSettings{}.enabled == false);

    // Reset.
    reset_settings(a);
    assert(a.tone_vol == def.tone_vol.load() && a.drone_src == def.drone_src.load() && a.temp_alarm == 85.f);

    // File round trip, and a missing file changes nothing.
    const auto dir = std::filesystem::temp_directory_path() / ("sysonify_settings_" + std::to_string(getpid()));
    const auto path = (dir / "sub/settings.ini").string();
    a.tone_octaves = 2.5f;
    assert(save_settings(a, "make", path));
    assert(!std::filesystem::exists(path + ".tmp"));
    Params d;
    std::string f3;
    load_settings(d, f3, path);
    assert(d.tone_octaves == 2.5f && f3 == "make");
    load_settings(d, f3, (dir / "missing.ini").string());
    assert(d.tone_octaves == 2.5f);
    std::filesystem::remove_all(dir);

    assert(!save_settings(a, "", "/proc/nope/settings.ini"));

    std::puts("settings_test: ok");
}
