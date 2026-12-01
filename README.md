# NRViewer

Linux viewer for an Elgato 4K60 Pro MK.2 capture input.

- 4K60 HDR capture to a fullscreen Vulkan/Wayland surface
- capture-card audio
- NVIDIA VFX SDK Video Frame Generation (VFG) at 2X/3X
- keyboard controls and a small OSD; no clickable UI

## Status

VFG 2X/3X works on the RTX 5090. 2X holds 60 presented fps from a 30 fps
source; 3X is host-conversion bound at 4K and reaches roughly 70-90 presented
fps. Native presentation is unchanged when frame generation is off.

DLSS 5 Neural Rendering is not implemented. The `[neural]` config block is
reserved and ignored.

## Build

```bash
nix build
./result/bin/nrviewer --help
```

The NVIDIA VFX runtime and model are proprietary. `nix/vfx-sdk.nix` fetches
the official Linux wheel; the flake opts into the unfree package locally.

## Usage

```bash
nrviewer                         # fullscreen viewer
nrviewer --probe                 # capture + Vulkan preflight
nrviewer --stream 300            # capture-only rate test
nrviewer --print-config          # effective TOML
nrviewer --write-config          # create ~/.config/NRViewer/config.toml
```

Keyboard: `G` cycles frame generation Off -> 2X -> 3X; `I` info OSD; `9`/`0`
or wheel volume; `M` mute; `Space` pause; `F` fullscreen; `Q`/`Esc` quit.
Keys require Wayland focus. The info OSD shows source and presented fps.

## Capture notes

P010 at 4K60 HDR:

```text
sc0710 sw_tonemap=0 hdr_bgr24=0 zero_copy=0 color_deep=2
```

and:

```toml
[capture]
format = "p010"
```

The patched driver is [`Orbsa/sc0710`, branch `P010`](https://github.com/Orbsa/sc0710/tree/P010).
Stock upstream has no P010 support.

For a 30 fps game carried in a 60 Hz signal, set `capture.decimate = 2`. V4L2
still receives 60 buffers; the app processes every second one. VFG 2X then
outputs 60 fps. Do not use this on a true 60 fps source.

## Performance notes

VFG runs in the CUDA-side VFX SDK. Frames are converted to RGB10A2 or BGRA8,
staged through pinned host memory, and presented through Vulkan. Generated
frames are paced over the source interval; the current source frame is delayed
by up to one source interval. 2X is the clean setting at 4K30.

## Repository layout

```text
src/
  app.*, main.cpp           startup, capture loop, keys, OSD
  config.*                  TOML parsing and defaults
  capture.*                 format probing and helpers
  output/
    capture_source.*        V4L2 MMAP capture and decimation
    vulkan_renderer.*       Vulkan device, HDR swapchain, VFG presentation
    vfg_generator.*         VFG engine, color conversion, pinned staging
    wayland_window.*        xdg-shell window, input, OSD
    audio_player.*          ALSA capture and playback
shaders/                    P010/BGR/PQ conversion and present shaders
nix/                        Nix package and NVIDIA runtime derivations
docs/ARCHITECTURE.md        design notes and research history
```

Tested on an RTX 5090 with a 4K240 HDR display, NixOS, kernel 6.18, Hyprland.
The capture driver is the local sc0710 P010 branch listed above.

## License

MIT. See [LICENSE](LICENSE). The NVIDIA VFX runtime and models remain under
NVIDIA's license.
