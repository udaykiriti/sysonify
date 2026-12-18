# sysonify changelog

Hear your machine: system activity turned into sound, with a GUI to map, watch, record and export it.
One numbered entry per step or iteration. Build with `cmake --build build -j4`; test with `ctest --test-dir build`.

## 1. Sine tone follows CPU load
miniaudio playback; pitch 110–880 Hz from `/proc/stat`, 50 ms glide.

## 2. Lock-free ring between sampler and audio thread
`SpscRing` (single producer, single consumer); the audio thread never locks or allocates. Test: `ring_test`.

## 3. Memory-pressure drone
PSI `/proc/pressure/memory` stall fraction drives a detuned low drone. Test: `psi_test`.

## 4. ImGui mapping panel
GLFW (Wayland) + Dear ImGui window: pick a metric per sound, sliders, live graphs. Sampling on its own
thread so sound continues while the window is hidden. Test: `mapping_test`.

## 5. Per-process mode
Follow a process tree by name or PID: its CPU share and RAM become sound sources. Test: `proctree_test`.

## 6. Percussion from system events
Hi-hat = context switches, tick = page faults, kick = disk I/O, from `/proc` counters (eBPF blocked:
needs `libbpf-devel`, `bpftool` and CAP_BPF). Soft clipping on the mix. Test: `events_test`.

## 7. Record, replay, WAV export
Sessions saved as CSV every 100 ms; replay through the synth; offline render to 48 kHz WAV. Synth moved to
`synth.hpp` so live and export share code. Test: `recording_test`.

## 8. Bug fixes and a faster scan
Fixed: two recordings in the same second overwrote each other; hidden scrollbar cut off controls.
`/proc` scan ~2x faster (raw `read`, `from_chars`). GUI waits for events instead of polling at vsync.

## 9. Saved settings, reset, clean shutdown
Settings in `~/.config/sysonify/settings.ini` (atomic write, values validated on load).
Ctrl+C/kill now close recordings and save settings. Test: `settings_test`.

## 10. Tabs, visualizers, top processes
Monitor / Sound / Visualizer / Session tabs. Oscilloscope, spectrum, 12 s spectrogram and drum lights
from the real audio output; event-rate graphs; top-8 table for the followed tree. Test: `scope_test`.

## 11. Follow mode ~4x cheaper
Re-read only tree members and new PIDs each tick, full rescan once a second (~1 ms vs ~4 ms per sample).

## 12. Terminal status line; hi-hat no longer triggered by sysonify itself
Live numbers in the terminal (only when stdout is a TTY). Default hi-hat threshold 3000 → 20000/s,
above the ~10k/s context switches the running app causes. Test: `status_test`.

## 13. Git, and a status line that fits narrow terminals
Project under git (one numbered commit per entry from here on). The status line is cut to the terminal's
width, re-read each update, so a narrow or resized terminal no longer fills with stale copies.

## 14. Stereo drums
Hi-hat panned right, tick left, kick centred; "Stereo width" slider (saved; 0 = old centred sound).
Balance pan law keeps centred voices at their old loudness. Mono and surround devices get the L/R mix;
visualizers read the mix. Tests: pan law, direction (hat louder right, tick louder left), width 0 identical
channels, 1- and 4-channel output.

## 15. README, architecture doc, screenshots, new look
README with screenshots captured while following a real `ninja -j4` build, and `docs/ARCHITECTURE.md`
with a thread diagram. New theme: purple/orange accents, a colour per signal, rounded controls, Noto Sans or
DejaVu Sans when installed. Command line: `--tab`, `--follow`, `--mute`, `--screenshot FILE.ppm --delay S`
(screenshots never save settings); `--help` exits 0, bad options exit 2. Test: `capture_test`.

## 16. MIT license, docs polish
MIT `LICENSE`. README: no emojis; GitHub note/tip/important/warning/caution boxes (Linux/Wayland only, volume,
upgrading thresholds, never run with sudo); idle vs build status line as a red/green diff; table of contents;
collapsible command-line reference and CSV format; roadmap checklist; license section crediting bundled
dependencies. ARCHITECTURE: real-time-safety warning for `render()`, a note on short-lived processes, a testing tip.

## 17. Follow mode counts short-lived processes
Tree CPU now includes reaped children's time (`cutime`/`cstime`), minus what a child already contributed
while alive. Busy children lasting 25 ms read 0.14 cores before and 1.00 now; 350 ms children read 0.99 (no
double counting). On a real clean `ninja -j4` build: 92.4 CPU-s measured vs 92.44 from `time` (old code: 5% low).

## 18. Installable app: launcher entry, icon, man page, version; works without sound
`cmake --install` puts the binary, a `.desktop` launcher entry, an SVG icon and a man page in place; the Wayland
app id matches the launcher entry, so the window gets the icon. `--version` (0.1.0). With no reachable sound
server, miniaudio's silent null backend used to make sysonify look broken; it now says so (terminal + banner)
and keeps the visuals running. A failed device open is no longer fatal, and GLFW errors are printed.

## 19. CI on GCC and Clang; X11 support
GitHub Actions builds, tests and trial-installs every push and pull request with GCC and Clang on Ubuntu 24.04.
GLFW's X11 backend is now enabled automatically when its headers are present (`-DSYSONIFY_X11` to force),
so sysonify also runs on X11 desktops. README: live CI badge, a tested apt dependency line.

## 20. Releases: AppImage, tarball, AppStream metadata
Pushing a `v*` tag builds, tests and publishes a GitHub Release with an AppImage, a tarball of the installed
tree and SHA256SUMS; the job fails if the tag doesn't match `project(VERSION)`. AppStream metainfo (validated
with appstream-util and appstreamcli) is installed so software centres can list sysonify with screenshots.
Work done by a parallel agent; reviewed and merged here.

## 21. Per-core CPU: heat strip and core chord
`/proc/stat` per-core load (up to 64 cores; offline cores, re-plugged cores and counters going backwards give a
quiet tick, not a spike). Monitor tab: a per-core heat strip over the last 30 s. Sound: a "core chord" where each
core plays a pentatonic note in the drone's key, level = load², 400 ms glide, spread across the stereo field,
real-time safe. Recordings keep their CSV format. Test: `cpu_test`, plus chord and settings checks.
Work done by a parallel agent; reviewed and merged here.

## 22. Sanitizers, strict warnings, concurrency and fuzz tests
`SYSONIFY_SANITIZE` (address,undefined or thread) and `SYSONIFY_WERROR` apply to sysonify's own code only. CI
now runs four jobs: GCC, Clang, ASan+UBSan and TSan, all with `-Werror`. New `concurrency_test` (ring, scope tap,
hit counters and the full sampler → render → GUI pipeline; shown to catch a race when a release store is
weakened) and `parsers_fuzz_test` (six parsers, thousands of mutated inputs). Bugs they found and fixed: a signed
overflow adding huge cutime+cstime, and CSV values above FLT_MAX turning into inf. Merged main passes all 13 tests
plain, under ASan+UBSan and under TSan. Work done by a parallel agent; reviewed and merged here.

## 23. Fuzz the per-core parser, run the core chord under TSan
`parsers_fuzz_test` now covers `parse_cpu_stat` and `busy_fraction` (real /proc/stat, old formats, core-number
gaps and out-of-range names, 64-bit-max counters, 64 KB lines). The concurrency pipeline test sends changing
per-core loads and changes the chord settings while rendering, so the chord runs under TSan. No new bugs.
Work done by a parallel agent; reviewed and merged here.

## 24. Network traffic: rain voice, Network graph, `net` column
`/proc/net/dev` rx+tx on physical cards only (cards with `/sys/class/net/<if>/device`; loopback and virtual
interfaces would double-count). Interfaces appearing, disappearing or resetting add nothing for that tick. The
"rain" voice: band-passed noise drops at random pitch and pan, density by the drum law above a threshold
(default 32 KB/s). Monitor tab graph. Recordings gain a last `net` column; 8-column files still load.
Work done by a parallel agent; reviewed and merged here.

## 25. Audio engine benchmark and a 4x faster worst case
New `render_bench` (idle, faded, typical, worst: 64 cores at 100% with every voice at full rate) asserts the
worst case stays above 20x realtime in optimized builds. Core chord notes are now rotating (cos, sin) oscillators
with the phase re-read each block, so they never drift; matching the old `std::sin` output within 3e-8 over 60 s
(`oscillator_test`). Glides toward silence are flushed to 0, fixing a ~5x slowdown from subnormal numbers that
set in minutes after a busy machine went idle. Worst case: ~15x -> ~67-92x realtime on this laptop.
Work done by a parallel agent; reviewed and merged here.

## 26. OSC output
New `src/osc.hpp`: an OSC 1.0 encoder (byte-exact against the spec's example) and a non-blocking IPv4 UDP sender.
The sampler thread sends cpu, mem, ctxt, faults, disk, tree cpu/mem and per-core loads every 100 ms. Session tab
section (enable, host, port, sent/error counts, last error), saved settings, `--osc HOST:PORT` for one run (not
saved), man page and `--help` updated. Off by default. Test: `osc_test` (encoding, padding, loopback, refused port).
Work done by a parallel agent; reviewed and merged here.

## 27. OSC sends network traffic
`/sysonify/net` (KB/s, received + sent), also during replay. Fix: a message too big for the buffer was sent as
an empty datagram and counted as sent; it now counts as an error. Test: exact 64-core message size.
Work done by a parallel agent; reviewed and merged here.

## 28. First release, v0.1.0
Tagged and published by the release workflow on its first run: AppImage, tarball and SHA256SUMS. Checked by
downloading: checksums match, and the Ubuntu-built AppImage runs on openSUSE. README gains a Download section.

## 29. Roadmap moves to docs/
The roadmap is now `docs/ROADMAP.md`, split into Done and Planned; the README links to it.

## 30. CPU temperature: warmth voice and over-temperature alarm
New `src/hwmon.hpp` finds the CPU sensor in `/sys/class/hwmon` (k10temp, zenpower, coretemp or cpu_thermal;
acpitz only as a fallback) and reads its hottest input, ignoring broken readings. A warmth tone, in the drone's
key, grows louder and brighter from 40 to 95 °C. At `temp_alarm` (default 85 °C) a soft two-note chime plays
every 2 s and stops 3 °C below it. Sound tab sliders, a Monitor graph with the threshold line, a `temp` CSV
column (older files still load), `/sysonify/temp` over OSC, and the status line. No sensor: the metric is simply
absent. Test: `hwmon_test` on fake sysfs trees, plus recording, settings, OSC, status and fuzz tests.
Work done by a parallel agent; reviewed and merged here.

## 31. Key, scale, sound presets and keyboard shortcuts
Pick the root note (C to B) and a scale: major pentatonic (the default, so nothing changes), minor pentatonic,
major, natural minor, dorian or whole-tone. The drone plays the root; the core chord and the warmth tone follow
the scale. Built-in presets: Default, Calm, Busy, Ambient, Alarm only; they keep your key. Shortcuts: M mute,
R record, 1-4 tabs, F11 fullscreen, ? or F1 help; ignored while typing. Mute is now also a checkbox. Old
settings files load with their exact drone pitch. Man page gains KEYBOARD and SOUND sections.
Work done by a parallel agent; reviewed and merged here.

## 32. Replay controls
The Session tab can now pause and resume a replay (Space), seek with a position slider (Left/Right jump 5 s),
play at 0.25x to 8x without changing pitch, and loop. Paused replays hold their sound steady. New
`--replay FILE.csv` starts a replay at launch. Timing lives in a clock-agnostic `ReplayClock`
(`src/replay.hpp`), tested by `replay_test`. WAV export is unchanged.
Work done by a parallel agent; reviewed and merged here.
