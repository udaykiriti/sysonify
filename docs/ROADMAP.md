# Roadmap

What sysonify does today and what is planned. The [changelog](../CHANGELOG.md) has the details of each step.

## Done

- Tone, drone and drums driven by `/proc`
- Follow a process tree, with a top-processes table
- Visualizers: waveform, spectrum, spectrogram
- Record, replay and WAV export
- X11 window support (switched on automatically when its headers are installed)
- Installable: launcher entry, icon, man page; CI on GCC and Clang
- Per-core chord, network rain, OSC output; sanitizer CI and a render benchmark

## Planned

- **eBPF backend:** per-event timing and per-process attribution for the drums, in a small privileged
  helper with `CAP_BPF`

> [!NOTE]
> Most distros disable unprivileged BPF, so eBPF needs its own helper with only `CAP_BPF`. The GUI itself
> will keep running without root.
