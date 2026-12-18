<h1 align="center">sysonify</h1>

<p align="center"><b>Hear your machine.</b><br>
CPU load becomes pitch, memory pressure becomes a drone, and context switches, page faults and disk I/O
become drums.<br>Follow one process tree, such as a build, and watch it on live graphs, a spectrum and a
spectrogram.</p>

<p align="center">
  <img alt="C++20" src="https://img.shields.io/badge/C%2B%2B-20-00599C?logo=cplusplus&logoColor=white">
  <img alt="Linux" src="https://img.shields.io/badge/platform-Linux-FCC624?logo=linux&logoColor=black">
  <img alt="Dear ImGui" src="https://img.shields.io/badge/GUI-Dear%20ImGui-7B3FA0">
  <img alt="miniaudio" src="https://img.shields.io/badge/audio-miniaudio-FF8C3C">
  <a href="https://github.com/udaykiriti/sysonify/actions/workflows/ci.yml"><img alt="CI" src="https://github.com/udaykiriti/sysonify/actions/workflows/ci.yml/badge.svg"></a>
  <a href="LICENSE"><img alt="MIT license" src="https://img.shields.io/badge/license-MIT-blue"></a>
</p>

<p align="center"><img src="docs/screenshots/hero.png" alt="sysonify following a ninja build: visualizer and monitor tabs" width="100%"></p>

<p align="center"><sub>Captured while following a real <code>ninja -j4</code> build. Four compilers each use a full core, and
the spectrogram shows the tone rising with CPU and a kick drum on each burst of disk activity.</sub></p>

<p align="center">
  <a href="#what-you-hear">What you hear</a> ·
  <a href="#features">Features</a> ·
  <a href="#download">Download</a> ·
  <a href="#build">Build</a> ·
  <a href="#install">Install</a> ·
  <a href="#usage">Usage</a> ·
  <a href="#osc-output">OSC output</a> ·
  <a href="docs/ARCHITECTURE.md">Architecture</a> ·
  <a href="CHANGELOG.md">Changelog</a>
</p>

---

> [!NOTE]
> sysonify is **Linux only**: it reads `/proc` and the kernel's pressure-stall (PSI) files. The window
> works on **Wayland** (KDE Plasma, GNOME, Sway, ...) and on **X11** when built with the X11 headers
> (see [Build](#build)).

## What you hear

| Sound | Driven by | Source |
|---|---|---|
| **Tone**: 110 → 880 Hz | CPU load (or any metric you pick) | `/proc/stat` |
| **Drone**: louder and wider | Memory stall time (PSI) | `/proc/pressure/memory` |
| **Hi-hat** (right) | Context switches/s | `/proc/stat` `ctxt` |
| **Tick** (left) | Page faults/s | `/proc/vmstat` `pgfault` |
| **Kick** (centre) | Disk I/O | `/proc/diskstats` |
| **Core chord** | Load of each CPU core | `/proc/stat` `cpuN` |
| **Rain** (scattered) | Network traffic, rx+tx | `/proc/net/dev` |
| **Warmth**: louder and brighter | CPU temperature, 40 to 95 °C | `/sys/class/hwmon` |
| **Alarm chime** every 2 s | CPU at or above 85 °C (adjustable) | `/sys/class/hwmon` |

Each sound can be driven by any of the machine-wide metrics or by the **followed process tree**: its share
of the CPU or its RAM. The drums are silent below a threshold you set, then add 4 hits/s each time the rate
doubles. You hear "how many times busier than usual", not the raw count.

Here is the terminal status line on an idle machine (red) and in the middle of a `ninja -j4` build (green).
Both lines are real readings:

```diff
- CPU   2.5% ->  116 Hz | mem stall  0.0% | ctxt   9337/s | faults    602/s | disk      0 KB/s
+ CPU  36.1% ->  233 Hz | mem stall  0.0% | ctxt   8447/s | faults   2625/s | disk      0 KB/s | followed 9 procs 32.9% CPU  9.9% RAM
```

> [!NOTE]
> **No sound?** If no sound server (PipeWire, PulseAudio, JACK) can be reached, sysonify still starts, says so
> in the terminal and in an orange banner, and keeps every graph and visualizer running. It doesn't fail
> silently.

> [!WARNING]
> **Start with your volume low**, especially on headphones. A busy machine can fire all three drums at once,
> and the mix is limited only at full scale. Each voice has its own volume slider on the **Sound** tab.

## Features

- **Monitor:** 30-second graphs of CPU, memory stall, context switches, page faults, disk and network, plus a
  **per-core heat strip** (one row per core).
- **Core chord:** every CPU core plays a soft note from the chosen scale in the drone's key, spread
  across the stereo field. A busy machine becomes a chord; an idle one goes quiet.
- **Key, scale and presets:** pick the root note and a scale (pentatonic, major, minor, dorian, whole-tone),
  or start from a preset: Default, Calm, Busy, Ambient or Alarm only.
- **CPU temperature:** a warmth tone that rises with heat, and a soft chime while the CPU is over 85 °C.
- **Network rain:** traffic on physical network cards (not `lo`, Docker, VM bridges or VPN tunnels,
  which would count it twice) plays as soft, randomly pitched drops. Silent below 32 KB/s by default.
- **Follow a process tree** by name or PID (`ninja`, `make`, `cargo`, `1234`) with a live
  **top-processes table**. It waits for a match, so you can set it up before starting the build.
- **Visualizer:** waveform, a 64-band spectrum, a 12-second spectrogram and lights that flash on each drum
  hit. All of them show the sound actually being played.
- **Sessions:** record the metrics to CSV, replay them through the synth (pause, seek, 0.25x to 8x speed,
  loop), or **export a WAV**.
- **Settings are saved** to `~/.config/sysonify/settings.ini`. Ctrl+C closes recordings and saves settings
  cleanly.
- **Terminal status line** when run from a terminal. When the output is piped, nothing is printed.
- **Real-time safe audio:** the audio thread never locks or allocates. Measurements reach it through a
  lock-free ring, and settings through atomics. See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

<table>
  <tr>
    <td><img src="docs/screenshots/sound.png" alt="Sound tab: tone, drone and percussion controls"></td>
    <td><img src="docs/screenshots/visualizer.png" alt="Visualizer tab: drum lights, waveform, spectrum, spectrogram"></td>
  </tr>
  <tr>
    <td align="center"><sub><b>Sound</b>: choose a source and adjust each voice</sub></td>
    <td align="center"><sub><b>Visualizer</b>: what you are hearing, drawn live</sub></td>
  </tr>
</table>

## Download

Each [release](https://github.com/udaykiriti/sysonify/releases) has:

- `sysonify-<version>-x86_64.AppImage`: one file for most x86-64 distros. `chmod +x` it and run it.
- `sysonify-<version>-linux-x86_64.tar.gz`: the installed tree (`bin/`, `share/`). Unpack it and run
  `bin/sysonify`, or copy it into `~/.local`.
- `SHA256SUMS`: check a download with `sha256sum -c SHA256SUMS --ignore-missing`.

> [!NOTE]
> Releases are built on Ubuntu 24.04 and need glibc 2.39 or newer. On older systems, [build from source](#build).

## Build

You need CMake ≥ 3.20, Ninja, a C++20 compiler (GCC or Clang), and the development packages for
Wayland, xkbcommon and OpenGL/EGL. If the X11 development headers are installed as well, X11 support is
switched on automatically. CI builds and tests with both GCC and Clang on Ubuntu 24.04 using exactly
these packages:

```sh
sudo apt-get install cmake ninja-build pkg-config g++ \
  libwayland-dev wayland-protocols libxkbcommon-dev libegl-dev libgl-dev mesa-common-dev \
  libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libxext-dev   # X11: optional
```

```sh
cmake -S . -B build -G Ninja
cmake --build build -j4
ctest --test-dir build          # 18 test programs
./build/sysonify
```

> [!TIP]
> **Sanitizers and strict warnings**, as CI runs them:
> `cmake -B build-asan -DCMAKE_CXX_COMPILER=clang++ -DSYSONIFY_SANITIZE=address,undefined -DSYSONIFY_WERROR=ON`
> (or `-DSYSONIFY_SANITIZE=thread`), then build and `ctest` as above.

> [!NOTE]
> The first configure downloads **GLFW 3.5.1** and **Dear ImGui 1.93.1**, so it needs network access.
> miniaudio is already included in `third_party/`. Configure prints `sysonify: X11 backend ON|OFF`;
> force it with `-DSYSONIFY_X11=ON` or `OFF`.

> [!TIP]
> On a laptop with limited RAM, keep the job count small (`-j4` or lower). The dependencies are small, but a
> full rebuild still compiles about 70 files.

## Install

```sh
cmake --install build --prefix ~/.local     # just for you, no root needed
# or system-wide:  sudo cmake --install build
```

This installs four files:

| File | Purpose |
|---|---|
| `bin/sysonify` | the program |
| `share/applications/sysonify.desktop` | puts **sysonify** in your app launcher, under System |
| `share/icons/hicolor/scalable/apps/sysonify.svg` | the launcher and taskbar icon |
| `share/man/man1/sysonify.1` | `man sysonify` |

> [!TIP]
> With `--prefix ~/.local`, make sure `~/.local/bin` is on your `PATH`. Most distributions add it
> automatically once the folder exists; log out and back in if the launcher doesn't show the icon at first.

To uninstall, delete those four files: `cat build/install_manifest.txt | xargs rm`.

## Usage

```sh
sysonify                                   # monitor the whole machine
sysonify --follow ninja                    # also follow a build (by process name or PID)
sysonify --replay session.csv              # replay a recording
sysonify --tab visualizer --mute           # open on a tab; --mute draws the sound without playing it
sysonify --screenshot shot.ppm --delay 10  # save the window after 10 s and quit (settings untouched)
```

> [!TIP]
> Run `sysonify --follow ninja`, start your build in another terminal, and listen. The tone climbs as the
> build fills the cores, the hi-hat speeds up with scheduler activity, and the kick marks bursts of disk
> activity. Following costs about 1% of one core.

<details>
<summary><b>Keyboard shortcuts</b></summary>

| Key | Action |
|---|---|
| `M` | Mute / unmute |
| `R` | Start / stop recording |
| `Space` | Pause / resume a replay |
| `Left` / `Right` | Seek a replay 5 s back / forward |
| `1` to `4` | Monitor, Sound, Visualizer, Session tab |
| `F11` | Fullscreen |
| `?` or `F1` | Show the shortcuts |

Shortcuts are ignored while you type in a text field.
</details>

<details>
<summary><b>Command-line reference</b></summary>

| Option | Meaning |
|---|---|
| `--follow NAME\|PID` | Follow this process name or PID, plus all its descendants. Overrides the saved target for this run. |
| `--replay FILE.csv` | Start replaying a recording at launch. |
| `--tab monitor\|sound\|visualizer\|session` | Tab to open on. |
| `--mute` | Render the sound (the visualizers still show it) but play silence. |
| `--screenshot FILE.ppm` | Save the window as a PPM image after `--delay` seconds, then quit. Settings are not saved. |
| `--delay SECONDS` | Wait before the screenshot (default 3). |
| `--version`, `-V` | Print the version and exit. |
| `--help`, `-h` | Show usage and exit 0. Unknown options exit 2. |

Convert a screenshot with `magick shot.ppm shot.png`.
</details>

<details>
<summary><b>Recording format</b></summary>

Recordings go to `~/sysonify-recordings/session-YYYYmmdd-HHMMSS.csv`, one row per 100 ms:

```csv
t,cpu,mem,tree_cpu,tree_mem,ctxt,faults,sectors,net,temp
0,0.025,0,0,0,9337,602,0,5120,61.5
0.1,0.361,0,0.329,0.099,8447,2625,0,7680,61.8
```

`cpu`, `mem`, `tree_cpu` and `tree_mem` are fractions from 0 to 1. `ctxt` and `faults` are per second.
`sectors` is 512-byte disk sectors per second, `net` is network bytes per second, `temp` is the CPU
temperature in °C (empty without a sensor). Older recordings without the `net` or `temp` column still load. **Export WAV** renders a recording with your current
settings, at 48 kHz stereo, next to the CSV.
</details>

> [!IMPORTANT]
> **Upgrading from an older build?** The default hi-hat threshold went from 3,000 to 20,000 context
> switches/s, because sysonify itself causes about 10,000/s while it runs. Settings saved by an older build
> keep the old value. Press **Sound → Reset sound settings** to get the new defaults.

> [!CAUTION]
> **Don't run sysonify with `sudo`.** Audio goes through your user session's PipeWire/PulseAudio server,
> which a root process usually can't reach, and nothing in sysonify needs root. Any future eBPF support
> will live in a small separate helper with only `CAP_BPF`.

## OSC output

sysonify can drive SuperCollider, Pure Data, Max or TouchOSC. Turn on **OSC output** on the Session tab
(off by default), or run `sysonify --osc 127.0.0.1:57120` for one session. Every 100 ms it sends UDP
messages:

| Address | Value |
|---|---|
| `/sysonify/cpu`, `/sysonify/mem` | float percent, 0 to 100 |
| `/sysonify/ctxt`, `/sysonify/faults` | float, per second |
| `/sysonify/disk`, `/sysonify/net` | float KB/s (network: received + sent) |
| `/sysonify/temp` | float °C, only if the machine has a CPU temperature sensor |
| `/sysonify/tree/cpu`, `/sysonify/tree/mem` | float percent, only while following a process tree |
| `/sysonify/cores` | int core count, then a float percent per core |

SuperCollider (sclang listens on 57120):

```supercollider
x = { |f = 220| SinOsc.ar(f, 0, 0.1) ! 2 }.play;
OSCdef(\cpu, { |msg| x.set(\f, 110 * (2 ** (msg[1] / 25))) }, '/sysonify/cpu');
```

Pure Data: `[netreceive -u -b 9000]` → `[oscparse]` → `[route sysonify]` → `[route cpu]`, then run
`sysonify --osc 127.0.0.1:9000`.

> [!NOTE]
> IPv4 only. "Sent" on the Session tab means handed to the kernel; with nothing listening, Linux reports
> "Connection refused" on alternate sends.

## Project layout

```
src/
  main.cpp        GUI, threads, command line
  synth.hpp       the sound engine (shared by live playback and WAV export)
  mapping.hpp     metric -> sound mappings, settings the GUI shares with the audio thread
  spsc_ring.hpp   lock-free single-producer/single-consumer ring
  cpu.hpp psi.hpp events.hpp proctree.hpp   readers for /proc
  scope.hpp       audio tap + FFT for the visualizers
  recording.hpp settings.hpp status.hpp capture.hpp
tests/            one self-checking program per module, run by ctest
docs/             architecture notes and screenshots
```

Development history is in [CHANGELOG.md](CHANGELOG.md), one numbered entry per step.

## Roadmap

See [docs/ROADMAP.md](docs/ROADMAP.md) for what is done and what is planned.

## License

[MIT](LICENSE) © 2026 udaykiriti.

Bundled and downloaded dependencies keep their own licenses: **miniaudio** (public domain or MIT-0, in
`third_party/`), **Dear ImGui** (MIT) and **GLFW** (zlib/libpng). The last two are downloaded at configure
time.
