# Architecture

sysonify runs three long-lived threads, plus one for a WAV export when one is running. The design rule is
simple: **the audio thread never waits**. It takes no locks, allocates no memory, and does no I/O, so a slow
`/proc` read or a busy GUI can never cause a click or a dropout.

```mermaid
flowchart LR
    subgraph kernel["Linux"]
        P1["/proc/stat<br/>/proc/vmstat<br/>/proc/diskstats<br/>/proc/net/dev"]
        P2["/proc/pressure/memory"]
        P3["/proc/#lt;pid#gt;/stat"]
        P4["/sys/class/hwmon"]
    end

    subgraph sampler["Sampler thread · every 100 ms"]
        S["read metrics<br/>follow process tree<br/>record / replay CSV"]
    end

    subgraph audio["Audio thread · miniaudio callback"]
        A["render(): tone, drone, drums<br/>pan + soft clip"]
    end

    subgraph gui["GUI thread · 10–30 fps"]
        G["ImGui tabs<br/>graphs, FFT, spectrogram"]
    end

    P1 & P2 & P3 & P4 --> S
    S -- "SpscRing#lt;Metrics#gt;<br/>lock-free" --> A
    S -- "atomics + mutex<br/>(latest values, top list)" --> G
    G -- "Params<br/>atomic floats" --> A
    A -- "ScopeTap<br/>atomic sample ring" --> G
    A --> OUT(("speakers"))
```

## How data moves between threads

| From → To | Carrier | Why this one |
|---|---|---|
| Sampler → Audio | `SpscRing<Metrics, 64>` (`spsc_ring.hpp`) | Lock-free, fixed size. The audio thread drains it and keeps only the latest sample. If it is full, the sampler drops a sample, and the next one replaces it anyway. |
| GUI → Audio | `Params`: one `std::atomic<float>` per slider (`mapping.hpp`) | Read once per callback with relaxed loads. Lock-free on every platform, checked by `static_assert`. |
| Audio → GUI | `ScopeTap`: 8192 atomic floats + write index (`scope.hpp`) | The GUI copies the latest 4096 samples for the waveform and FFT. A copy that overlaps a write shows a mix of old and new samples for one frame, which is harmless in a plot. |
| Audio → GUI | `HitCounters`: atomic counters | A drum light flashes when its counter changes. |
| Sampler ↔ GUI | `Shared`: atomics for the numbers, a mutex for strings and lists | The sampler isn't real-time, so a mutex is fine there. |

Sampling runs on its own thread rather than in the GUI loop. On Wayland, `glfwSwapBuffers` can block while
the window is hidden, and the sound has to keep following the machine anyway.

## The synth (`synth.hpp`)

> [!WARNING]
> **Keep `render()` real-time safe.** It runs on the audio thread: no `new`/`malloc`, no growing
> `std::vector` or `std::string`, no locks, no file or console I/O, no syscalls. Breaking this rule causes
> occasional audible dropouts, not crashes, so tests won't catch it. Pass new settings through `Params`
> atomics and new measurements through `Metrics`.

`render(Synth&, float* out, frames, channels)` is the whole engine. Live playback (the miniaudio callback)
and offline **Export WAV** both call it, so an export sounds exactly like what you heard.

- **Tone:** a sine wave. Pitch is `base × 2^(octaves × value)`, gliding over 50 ms so changes never click.
- **Drone:** a root, a detuned copy of it and a fifth. Intensity is `√(clamp(value × gain))`, swelling over
  300 ms. The detuning widens as pressure rises.
- **Drums:** Poisson-triggered. Each sample fires with probability `hits_per_sec / sample_rate`, so hits
  arrive at irregular moments like real events, not on a grid. A random-number generator that never
  allocates provides the noise and the timing.
  `hits_per_sec = min(25, 4 × log2(rate / threshold))` above the threshold.
- **Rain:** network bytes/s (rx + tx from `/proc/net/dev`, physical NICs only) on the same Poisson law.
  Each drop is noise through a band-pass at a random 2.5–6 kHz, 20 ms long, panned at random across the
  stereo width. Interfaces that appear, vanish or reset between samples add nothing, so there are no spikes.
- **Key:** `root` (C..B) and `scale` (`kScales` in `mapping.hpp`: major pentatonic by default, minor
  pentatonic, major, natural minor, dorian, whole-tone; `constexpr` tables, so `render()` only indexes them).
  The drone's base pitch *is* the key: picking a root moves `drone_base_hz` to that note (A = 55 Hz, equal
  temperament) in the octave nearest the current pitch, and moving the slider sets `root` to the nearest
  note. The default 55 Hz is exactly A1, so the default key (A major pentatonic) sounds as before. On load
  the drone pitch wins: a file from before `root` existed keeps its pitch and gets the nearest note.
- **Core chord:** one sine per CPU core (up to 64), on the scale two octaves above the drone root, an
  octave every *n* cores (*n* = notes in the scale, 5 for the pentatonics). Level is load², swelling over 400 ms, scaled by 1/√cores; notes are
  spread across the stereo width. Per-core load travels in `Metrics` (live only, not in recordings).
- **Warmth:** CPU temperature (`hwmon.hpp`) as a tone a pure twelfth (3:1) above the drone root, or an
  augmented fifth plus an octave in the whole-tone scale, which has no fifth. Warmth is
  `(°C − 40) / 55` clamped to 0..1 (silent at 40 °C, full at 95 °C), gliding over 1 s; it sets both the
  level and the brightness, as the 2nd and 3rd harmonics fade in with it. No sensor means NaN: silent.
- **Alarm:** at or above `temp_alarm` (default 85 °C) a falling 880 → 660 Hz chime, 250 ms decay, starts
  every 2 s. It stops only once the temperature is 3 °C below the threshold, so a reading that hovers at
  the line doesn't start and stop it every sample. The state is kept per `Synth`, so WAV export and
  replay chime exactly as live does.
- **Mix:** the hi-hat is panned right and the tick left, using a balance law so the centre stays at full
  level. Each channel is then soft-clipped with `tanh`.

## Presets and keys

Sound presets (`kPresets` in `settings.hpp`) are `constexpr` lists of `kFloatSettings` keys and values.
`apply_preset()` stores the defaults, then the preset's values clamped to each setting's range, through the
same `Params` atomics as the sliders. It keeps the key (root, scale, drone pitch) and touches nothing
outside `Params` (follow target, OSC). "Reset sound settings" is the Default preset plus the default key.

GUI keyboard shortcuts (M mute, R record, 1-4 tabs, F11 fullscreen, ? or F1 help, and during a replay
Space pause / resume and Left / Right seek 5 s) are read in `shortcuts()` in `main.cpp` and ignored while
`io.WantTextInput` is set, so typing in a text field never triggers them. Mute is an atomic the audio
callback reads.

## Replay (`replay.hpp`)

`ReplayClock` turns a time into a row of the recording: position = anchor + (now − anchor time) × speed,
held still while paused, wrapped with `fmod` when looping, clamped to the end otherwise. Every change
(pause, speed, loop, seek) re-anchors at the current position, so nothing jumps. It takes the time as an
argument (`now_s()`, the steady clock, in `main.cpp`), so `tests/replay_test.cpp` drives it by hand.

The clock and the recording live in `Shared` under its mutex. The GUI changes the clock there; each
100 ms tick the sampler asks it for the row to play and pushes that row through the usual SPSC ring, or
drops the recording once a non-looping replay has ended. Paused, the sampler pushes the same row every
tick, so the synth holds its sound and the visualizers keep running. Speed only changes which row is
fed (8x skips rows), never the synth's pitches. The audio callback and `render()` are unchanged.
WAV export does not use the clock: it renders every row once at 1x.

## Following a process tree (`proctree.hpp`)

> [!NOTE]
> A process that starts *and* exits between two samples is never seen itself, but its CPU is still counted:
> when its parent reaps it, the kernel adds the child's total time to the parent's `cutime`/`cstime`, which
> sysonify reads. Time a child already contributed while alive is subtracted when it vanishes, so nothing
> is counted twice. On a real `ninja -j4` build the result matched `time`'s user+sys within 0.1%. The only
> CPU still missed is from processes whose reaper is outside the followed tree.

Each tick reads `/proc/<pid>/stat` only for processes already in the tree and for PIDs it hasn't seen
before. A full rescan runs once a second. This is safe because a process outside the tree can't become
a descendant later: when a parent dies, its children move up the tree, never down. The one exception is
a process that later `exec`s into the followed name, which the once-a-second rescan catches. That brings
a sample down from ~4 ms to ~1 ms. The test suite checks the exec case and the one-second limit.

CPU is measured as the difference in `utime + stime + cutime + cstime` between samples. A process that has just joined
the tree only gets its CPU counted from its second sample, because its earlier cached reading is out of
date. The top-processes table uses 1-second windows, because at 100 ms one clock tick is already 10% of a
core.

## CPU temperature (`hwmon.hpp`)

At start, the sampler picks one directory under `/sys/class/hwmon` by its `name` file: a CPU driver
(`k10temp`, `zenpower`, `coretemp`, `cpu_thermal`) first, `acpitz` as a fallback, the lowest `hwmonN` on a
tie. Each sample then reads its `temp*_input` files (millidegrees) and keeps the hottest; values outside
−50..150 °C are a broken sensor and are skipped. With no sensor the reading is NaN: the graph says so, the
voices stay silent, nothing is sent over OSC and the CSV cell is empty. Nothing is printed. The selection
and parsing take a root path, so `hwmon_test` runs them on fake trees.

## OSC output (`osc.hpp`)

Off by default. When on, the **sampler thread** encodes each sample as OSC 1.0 messages (one UDP datagram
each, no bundles) into a stack buffer and sends them on a connected, non-blocking IPv4 socket. The target is
resolved with `getaddrinfo` only when the GUI changes host or port (they apply when the field loses focus),
never per sample and never on the audio thread. A failed send (e.g. `ECONNREFUSED` when nothing listens) is
counted and shown on the Session tab, never printed or thrown. Addresses (`/sysonify/cpu`, `mem`, `ctxt`,
`faults`, `disk`, `net`, `temp`, `tree/cpu`, `tree/mem`, `cores`) and their units are in `sysonify(1)`.

## Files sysonify writes

| What | Where | Safety |
|---|---|---|
| Settings | `$XDG_CONFIG_HOME/sysonify/settings.ini` | Written to a temp file and then renamed over the old one, so a crash can't leave half a file. Every value is checked on load: out-of-range values are clamped, and NaN, junk or unknown keys are ignored. |
| Recordings | `~/sysonify-recordings/session-*.csv` (`t,cpu,mem,tree_cpu,tree_mem,ctxt,faults,sectors,net,temp`; `temp` empty without a sensor; older 8- and 9-column files still load) | A unique name every time, flushed every second, closed cleanly on Ctrl+C. A bad file is rejected with the number of the first bad line instead of being half-loaded. |
| WAV exports | next to the CSV | Never overwrites: adds `-1`, `-2`, … to the name. |

## Tests

> [!TIP]
> Run one test with its output shown: `ctest --test-dir build -R proctree --output-on-failure`. Each test
> is also a plain program you can run directly, for example `./build/proctree_test`.

Each module has a self-checking program in `tests/` that keeps its asserts in release builds. `ctest` runs
them all. Several use the real system: following a forked busy child, an `exec` into a new name, sampling
live `/proc` counters, and the spectrum of real synth output peaking at the expected pitch.
