# NRViewer

Minimal Linux video viewer for a live **Elgato 4K60 Pro MK.2** capture input:

- 4K60 HDR capture → lowest-latency HDR presentation on Hyprland/Wayland
- capture-card audio
- optional native NVIDIA **DLSS-G Multi Frame Generation (MFG)** at 2X/3X,
  with NV optical flow and DLSS-G interpolation on the 4K FP16 HDR surface
- no editor, no recording, no virtual camera, no clickable UI — configuration
  lives in `~/.config/NRViewer/config.toml`; controls are keyboard/OSD only

**Status:** the viewer path is working end-to-end — 4K60 HDR capture → Vulkan
PQ pipeline → fullscreen Wayland output, capture-card audio, and native
Vulkan DLSS-G 2X/3X MFG with `G` cycling Disabled → 2X → 3X.

**DLSS 5 Neural Rendering is not implemented.** There is no NR toggle and the
`[neural]` config section is reserved; the executable warns and ignores it. Only
DLSS-G MFG is wired.

The full feasibility evidence, architecture, config contract, and build order are in
[`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md). A commented starter config is in
[`config.example.toml`](config.example.toml).

The P010-capable MK.2 driver used in testing lives in
[`Orbsa/sc0710`](https://github.com/Orbsa/sc0710/tree/P010) on the `P010` branch.

## Language

**C++20** (not C, not Rust). Vulkan, V4L2, Wayland, PipeWire, and NVIDIA NGX are C
ABI; C++20 gives RAII and zero-cost wrappers without an FFI layer for every API.
The NGX Vulkan SDK and Veyra’s engine are C++ as well. Rust would add unsafe FFI
surface around the GPU/DMA boundary for no benefit at this scale.

## Build

```bash
nix build
./result/bin/nrviewer --help
```

The wrapped binary adds `/run/opengl-driver/lib` to `LD_LIBRARY_PATH` so the
NVIDIA NGX core (`libnvidia-ngx.so.1`) and the DLSS-G runtime can be loaded.

Development shell:

```bash
nix develop
cmake -S . -B build -G Ninja
cmake --build build
./build/nrviewer --stream 120
```

## Usage

```bash
nrviewer                         # fullscreen capture viewer
nrviewer --probe                 # capture + Vulkan preflight, no window
nrviewer --stream 300            # dequeue/requeue 300 frames, report the rate
nrviewer --verbose               # enumerate every format, size, and interval
nrviewer --print-config          # effective TOML
nrviewer --write-config          # create ~/.config/NRViewer/config.toml
nrviewer --no-gpu                # capture-only (with --probe/--stream)
```

Keyboard: `G` cycles MFG Disabled → 2X → 3X, `I` toggles the info OSD (auto-fades
after 4 s without input), `9`/`0` or the mouse wheel change volume, `M` mute,
`Space` pause/freeze, `F` fullscreen, `Q`/`Esc` quit. These keys are fixed; the
viewer must have Wayland keyboard focus. The info OSD reports both source and
presented FPS so MFG is measurable. MFG output is constrained by the display: a
60 fps source needs a display above 60 Hz, while a 30 fps source with
`capture.decimate = 2` fits 2X on a 60 Hz display. With a slower surface the
compositor/mailbox drops generated frames.

Generated frames are paced across the source interval instead of being
submitted back-to-back. This is what makes them visible: a burst of frames
reaches a mailbox swapchain faster than the compositor can scan it out, so only
the last frame is shown. The tradeoff is that the real source frame is delayed
by up to one source interval (about 22 ms for 30 fps 3X).

**Quality limit:** this is DLSS-G fed by capture-card optical flow, not by an
engine. There is no real depth buffer, no HUD-less color buffer, and no UI-alpha
buffer. Expect smearing on HUD/UI, disocclusions, and bad flow at cuts or very
fast motion; 3X compounds this. 2X is the cleaner setting on captured content.

Capture does not change the negotiated format. For HDR, load `sc0710` with
`sw_tonemap=0 hdr_bgr24=0 zero_copy=0` and set `[capture] format = "p010"` for
10-bit BT.2020/PQ 4:2:0, or use `zero_copy=1` with BGR24 for 8-bit 4:4:4.
The patched driver exposes P010 on the MK.2; stock upstream does not.

For a 30 fps game carried in a 60 Hz PS5 signal, set `capture.decimate = 2`. V4L2
still receives all 60 buffers because the capture card and HDMI timing are
unchanged, but the app skips the 25 MB copy, color conversion, NVOF and DLSS-G
work on every other buffer. That yields 30 unique source frames; MFG 2X then
presents 60 fps. Do not set this on a true 60 fps source.

## Repository layout

```text
src/
  main.cpp, app.*           startup, capture loop, keyboard/OSD orchestration
  config.*                  TOML config and CLI defaults
  output/
    capture_source.*        V4L2 MMAP capture, P010/BGR24/YUYV, decimation
    vulkan_renderer.*       Vulkan device, HDR swapchain, color/MFG present
    frame_generator.*       NGX DLSS-G + NVOF frame generation
    wayland_window.*        xdg-shell fullscreen window, key/pointer, OSD
    audio_player.*          ALSA capture -> playback bridge
shaders/                    PQ/BT.2020 conversion, P010 decode, present, flow
nix/                        Nix package, NVIDIA DLSS SDK derivation
docs/ARCHITECTURE.md        design and feasibility record
config.example.toml         commented configuration
```

## Hardware this is designed against

| Part | Value |
|---|---|
| GPU | NVIDIA RTX 5090, driver 620.73.04 |
| Capture | Elgato 4K60 Pro MK.2 (`12ab:0710`), Linux `sc0710` driver |
| Display | 4K240 HDR-capable OLED (DP-3), plus a 4K60 SDR panel (DP-2) |
| OS | NixOS, kernel 6.18, Hyprland 0.57 (HDR enabled) |

## Verified on this machine

- Native Vulkan **DLSS-G** through NVIDIA's Linux DLSS SDK works:
  `FrameGeneration_Available=1`, `MultiFrameCountMax=5`, 4K FP16 HDR feature
  created, 150/150 evaluations of five generated frames per source succeeded.
- **DLSS 5 NR research spike (not integrated):** through DLSS5VKLayer/Wine,
  Feature 18 created on the 5090 with real NV optical flow. Measured ≈9–10 ms
  per frame at 1080p, ≈30 ms at 4K. No NR code path exists in the viewer yet.
- **4K60 HDR capture** works with the patched `sc0710` loaded as
  `sw_tonemap=0 hdr_bgr24=0 zero_copy=0`: P010 10-bit 4:2:0, BT.2020/PQ/limited,
  60 fps, 24,883,200-byte frames. Captured frames decoded to 659 unique Y levels
  with evenly distributed low 2 bits, i.e. genuine 10-bit.
- BGR24 8-bit 4:4:4 PQ remains available on the stock driver (`zero_copy=1`);
  the P010 driver path uses host unpacking and the copy path. The default
  software tonemap only reaches ~26 fps.
- **Live viewer** measured 59.9 fps at 4K with a 10-bit HDR10 PQ swapchain
  (`A2B10G10R10`, ST2084), 1–3 ms renderer time, and 48 kHz stereo audio
  (`read == written`, startup underruns only).
- **Live MFG** measured with native Vulkan DLSS-G: a 30 fps P010 source at 4K
  produces a 60 fps display cadence at 2X and ~90 fps at 3X, with NV optical
  flow at 960×540 and DLSS-G evaluating on the 4K FP16 color image. Screen
  capture at 120 Hz confirms the changed intervals (native ≈4 capture frames,
  2X ≈2, 3X ≈1–3). The NATIVE path is unchanged when `G` is Disabled.
- **Remaining:** DLSS 5 NR integration. There is no NR toggle; the config schema
  and research are present, and the viewer warns then continues without NR.

## License

MIT. See [`LICENSE`](LICENSE).
