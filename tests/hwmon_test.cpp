// Self-check for finding the CPU temperature sensor and reading it, on fake sysfs trees in a temp dir,
// plus the warmth and alarm mappings and the warmth/alarm voices.
#include <cassert>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <unistd.h>

#include "hwmon.hpp"
#include "synth.hpp"

namespace fs = std::filesystem;

static void put(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p) << text;
}

int main() {
    // Parsing one temp*_input.
    assert(parse_millideg("45250\n") == 45.25);
    assert(parse_millideg("-5000") == -5.0);
    for (const char* bad : {"", "\n", "abc", "45x", "1e3", "255000", "-128000", "150000", "99999999999999999999"})
        assert(!parse_millideg(bad));
    assert(cpu_sensor_rank("k10temp") == 0 && cpu_sensor_rank("coretemp") == 0 && cpu_sensor_rank("acpitz") == 1 &&
           cpu_sensor_rank("nvme") == -1 && cpu_sensor_rank("") == -1);

    const fs::path root = fs::temp_directory_path() / ("sysonify_hwmon_" + std::to_string(getpid()));
    fs::remove_all(root);

    // No hwmon directory at all, then an empty one, then only non-CPU sensors: absent, quietly.
    assert(find_cpu_hwmon(root).empty() && std::isnan(TempSampler(root).sample()));
    fs::create_directories(root);
    assert(find_cpu_hwmon(root).empty());
    put(root / "hwmon0/name", "BAT0\n");
    put(root / "hwmon1/name", "nvme\n");
    put(root / "hwmon1/temp1_input", "70000\n");
    put(root / "hwmon2/name", "amdgpu\n");
    put(root / "hwmon2/temp1_input", "80000\n");
    assert(find_cpu_hwmon(root).empty() && std::isnan(TempSampler(root).sample()));

    // acpitz is the fallback...
    put(root / "hwmon3/name", "acpitz\n");
    put(root / "hwmon3/temp1_input", "43000\n");
    assert(find_cpu_hwmon(root) == root / "hwmon3" && TempSampler(root).sample() == 43.f);

    // ...a real CPU driver wins over it: coretemp with several inputs reports the hottest; labels and
    // other files are ignored.
    put(root / "hwmon10/name", "coretemp\n");
    put(root / "hwmon10/temp1_input", "61000\n");  // package
    put(root / "hwmon10/temp1_label", "Package id 0\n");
    put(root / "hwmon10/temp2_input", "58000\n");
    put(root / "hwmon10/temp3_input", "67500\n");
    put(root / "hwmon10/temp3_max", "100000\n");
    put(root / "hwmon10/temp4_input", "59000\n");
    assert(find_cpu_hwmon(root) == root / "hwmon10" && TempSampler(root).sample() == 67.5f);

    // Two CPU drivers: the lowest hwmon number wins (hwmon9 before hwmon10, not alphabetical).
    put(root / "hwmon9/name", "k10temp");  // no trailing newline
    put(root / "hwmon9/temp1_input", "52125\n");
    assert(find_cpu_hwmon(root) == root / "hwmon9" && TempSampler(root).sample() == 52.125f);

    // Garbage and out-of-range values are skipped; an unreadable "file" (a directory) too.
    put(root / "hwmon9/temp2_input", "garbage\n");
    put(root / "hwmon9/temp3_input", "255000\n");  // broken sensor
    put(root / "hwmon9/temp4_input", "");
    fs::create_directories(root / "hwmon9/temp5_input");
    assert(TempSampler(root).sample() == 52.125f);
    // Every input bad: absent, not 0.
    put(root / "hwmon9/temp1_input", "-128000\n");
    assert(std::isnan(read_max_temp(root / "hwmon9")));
    // The sensor disappearing after start reads as absent, no error.
    const TempSampler gone(root);
    fs::remove_all(root / "hwmon9");
    assert(std::isnan(gone.sample()));
    fs::remove_all(root);

    // This machine: whatever it has, the result is NaN or sane.
    const TempSampler real;
    const float t = real.sample();
    assert(std::isnan(t) || (t > -50 && t < 150));
    std::printf("hwmon_test: this machine: %s -> %.1f C\n", real.dir().empty() ? "no sensor" : real.dir().c_str(), t);

    // Mappings.
    assert(warmth(NAN) == 0 && warmth(20) == 0 && warmth(40) == 0 && warmth(95) == 1 && warmth(120) == 1);
    assert(std::fabs(warmth(67.5) - 0.5) < 1e-9);
    assert(!alarm_on(false, NAN, 85) && !alarm_on(true, NAN, 85));
    assert(!alarm_on(false, 84.9, 85) && alarm_on(false, 85, 85));
    assert(alarm_on(true, 83, 85) && alarm_on(true, 82, 85) && !alarm_on(true, 81.9, 85));  // 3 C hysteresis

    // Voices alone (everything else muted): energy of 1 s at a given temperature.
    auto energy = [](Synth& s, float temp) {
        s.last.temp = temp;
        std::vector<float> o(48000 * 2);
        render(s, o.data(), 48000, 2);
        double e = 0;
        for (float x : o) {
            assert(std::isfinite(x) && std::fabs(x) <= 1.f);
            e += x * x;
        }
        return e;
    };
    {
        Params w;  // warmth only
        w.tone_vol = w.drone_vol = w.chord_vol = w.alarm_vol = 0.f;
        Synth s(w);
        assert(energy(s, NAN) == 0 && energy(s, 40) == 0);  // no sensor, or cool: silent
        Synth s2(w), s3(w);
        energy(s2, 70);
        energy(s3, 95);
        const double warm = energy(s2, 70), hot = energy(s3, 95);  // second second: the glide has settled
        assert(warm > 1 && hot > 2 * warm);
        w.temp_vol = 0.f;
        Synth s4(w);
        assert(energy(s4, 95) == 0);
    }
    {
        Params a;  // alarm only, threshold 85
        a.tone_vol = a.drone_vol = a.chord_vol = a.temp_vol = 0.f;
        Synth s(a);
        assert(energy(s, 84) == 0);
        assert(energy(s, 86) > 1 && s.alarm);
        // Hysteresis: 83 C keeps it on; 81 C turns it off (only the last note's tail remains).
        energy(s, 83);
        assert(s.alarm);
        energy(s, 81);
        assert(!s.alarm && energy(s, 81) == 0);
        // One chime cycle is 2 s: two 1 s windows differ (notes at 0 and 0.3 s, then silence).
        Synth c(a);
        const double first = energy(c, 90), second = energy(c, 90), third = energy(c, 90);
        assert(first > 20 * second && third > 20 * second);
    }

    std::puts("hwmon_test: ok");
}
