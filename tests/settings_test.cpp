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

    // Key and scale: round trip; out of range or fractional is ignored.
    {
        Params k;
        k.scale = 3;
        k.root = 2;
        k.drone_base_hz = static_cast<float>(root_hz(2, 55));
        std::stringstream ks;
        save_settings(k, "", ks);
        Params k2;
        load_settings(k2, f3, ks);
        assert(k2.scale == 3 && k2.root == 2 && k2.drone_base_hz == k.drone_base_hz.load());
        std::stringstream kbad("scale=6\nscale=-1\nscale=1.5\nroot=12\nroot=-1\n");
        load_settings(k2, f3, kbad);
        assert(k2.scale == 3 && k2.root == 2);
        std::stringstream kedge("scale=5\nroot=0\n");  // root alone: the drone moves to that note
        load_settings(k2, f3, kedge);
        assert(k2.scale == 5 && k2.root == 0 && std::fabs(k2.drone_base_hz - 65.406f) < 0.01f);
    }
    // A file from before root/scale existed: same drone pitch, scale 0, root = the nearest note.
    {
        Params o;
        std::stringstream old("drone_base_hz=60\nchord_vol=0.2\n");
        load_settings(o, f3, old);
        assert(o.drone_base_hz == 60.f && o.root == 11 && o.scale == 0);
        Params o2;
        std::stringstream old2("chord_vol=0.2\n");
        load_settings(o2, f3, old2);
        assert(o2.drone_base_hz == def.drone_base_hz.load() && o2.root == def.root.load());
    }

    // Presets: only known sound settings, values inside each range, the key kept; Default = defaults.
    for (int i = 0; i < kPresetCount; ++i) {
        for (const auto& [key, v] : kPresets[i].values) {
            if (!key) continue;
            int found = 0;
            for (const auto& s : kFloatSettings)
                if (std::string_view(key) == s.key) {
                    ++found;
                    assert(v >= s.lo && v <= s.hi);
                    assert(s.field != &Params::drone_base_hz);
                }
            assert(found == 1);
        }
        Params pp;
        pp.root = 4;
        pp.scale = 2;
        pp.drone_base_hz = 41.2f;
        pp.tone_src = kSrcTreeCpu;
        apply_preset(pp, i);
        assert(pp.root == 4 && pp.scale == 2 && pp.drone_base_hz == 41.2f && pp.tone_src == def.tone_src.load());
    }
    {
        Params dp;
        dp.tone_vol = 0.01f;
        dp.hat_thresh = 999.f;
        apply_preset(dp, 0);
        for (const auto& s : kFloatSettings) assert((dp.*s.field).load() == (def.*s.field).load());
        for (const auto& s : kIntSettings) assert((dp.*s.field).load() == (def.*s.field).load());
        Params al;
        apply_preset(al, kPresetCount - 1);  // Alarm only: just the chime is left
        assert(std::string_view(kPresets[kPresetCount - 1].name) == "Alarm only");
        for (const auto& s : kFloatSettings)
            if (std::string_view(s.key).ends_with("_vol")) assert(((al.*s.field).load() > 0) == (s.field == &Params::alarm_vol));
    }
    // Reset puts the key back too.
    {
        Params r;
        r.root = 1;
        r.scale = 4;
        reset_settings(r);
        assert(r.root == def.root.load() && r.scale == def.scale.load());
    }

    std::puts("settings_test: ok");
}
