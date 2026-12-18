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
  <img alt="tests" src="https://img.shields.io/badge/tests-10%20passing-2EA043">
</p>

<p align="center"><img src="docs/screenshots/hero.png" alt="sysonify following a ninja build: visualizer and monitor tabs" width="100%"></p>

<p align="center"><sub>Captured while following a real <code>ninja -j4</code> build. Four compilers each use a full core, and
the spectrogram shows the tone rising with CPU and a kick drum on each burst of disk activity.</sub></p>

---

## What you hear

| Sound | Driven by | Source |
|---|---|---|
| 🎵 **Tone**: 110 → 880 Hz | CPU load (or any metric you pick) | `/proc/stat` |
| 🌫️ **Drone**: louder and wider | Memory stall time (PSI) | `/proc/pressure/memory` |
| 🥁 **Hi-hat** (right) | Context switches/s | `/proc/stat` `ctxt` |
| 🔔 **Tick** (left) | Page faults/s | `/proc/vmstat` `pgfault` |
| 💥 **Kick** (centre) | Disk I/O | `/proc/diskstats` |

Each sound can be driven by any of the machine-wide metrics or by the **followed process tree**: its share
of the CPU or its RAM. The drums are silent below a threshold you set, then add 4 hits/s each time the rate
doubles. You hear "how many times busier than usual", not the raw count.

## Features

- **Monitor:** 30-second graphs of CPU, memory stall, context switches, page faults and disk.
- **Follow a process tree** by name or PID (`ninja`, `make`, `cargo`, `1234`) with a live
  **top-processes table**. It waits for a match, so you can set it up before starting the build.
- **Visualizer:** waveform, a 64-band spectrum, a 12-second spectrogram and lights that flash on each drum
  hit. All of them show the sound actually being played.
- **Sessions:** record the metrics to CSV, replay them through the synth, or **export a WAV**.
- **Settings are saved** to `~/.config/sysonify/settings.ini`. Ctrl+C closes recordings and saves settings
  cleanly.
- **Terminal status line** when run from a terminal:
  ```
  CPU   2.5% ->  116 Hz | mem stall  0.0% | ctxt   9337/s | faults    602/s | disk      0 KB/s
  ```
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

## Build

Linux only: it reads `/proc` and PSI. The GLFW window uses the **Wayland** backend.

You need CMake ≥ 3.20, Ninja, a C++20 compiler, and the development packages for Wayland
(`wayland-client`, `wayland-cursor`, `wayland-egl`), `xkbcommon` and OpenGL/EGL. GLFW 3.5.1 and Dear ImGui
1.93.1 are downloaded and built by CMake. miniaudio is included in `third_party/`.

```sh
cmake -S . -B build -G Ninja
cmake --build build -j4
ctest --test-dir build          # 10 test programs
./build/sysonify
```

## Usage

```sh
sysonify                                   # monitor the whole machine
sysonify --follow ninja                    # also follow a build (by process name or PID)
sysonify --tab visualizer --mute           # open on a tab; --mute draws the sound without playing it
sysonify --screenshot shot.ppm --delay 10  # save the window after 10 s and quit (settings untouched)
```

A typical session: run `sysonify --follow ninja`, start your build in another terminal, and listen. The
tone climbs as the build fills the cores, the hi-hat speeds up with scheduler activity, and the kick
marks bursts of disk activity.

**Recordings** go to `~/sysonify-recordings/session-YYYYmmdd-HHMMSS.csv`, one row per 100 ms
(`t,cpu,mem,tree_cpu,tree_mem,ctxt,faults,sectors`). **Export WAV** renders one with your current
settings, at 48 kHz stereo, next to the CSV. It never overwrites an existing file.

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

- **eBPF backend:** per-event timing and per-process attribution for the drums, in a small privileged
  helper with `CAP_BPF`, so the audio app keeps running as a normal user.
- X11 window support (GLFW's X11 backend needs Xinerama and Xcursor development headers).
