# NRViewer — architecture and build plan

Status: **live 10-bit HDR capture → audio → NVIDIA VFG 2X/3X implemented**.
The current binary captures 4K60 P010 HDR (or BGR24/YUYV from the stock driver),
presents fullscreen via Vulkan/Wayland with a 10-bit HDR10 swapchain, plays
capture audio, and interpolates the final RGB frames with NVIDIA VFX SDK Video
Frame Generation. The old DLSS-G/NVOF path and its notes below are retained as
research history; it is not initialized by the current build. NR remains a
separate milestone and is explicitly warned as not wired.

Target: a minimal Linux viewer that takes the Elgato 4K60 Pro MK.2 input, presents it
with HDR and minimal latency, plays the capture-card audio, and can apply the two
Veyra features that matter here — **DLSS 5 Neural Rendering (NR)** and **DLSS-G
Multi Frame Generation (MFG)** — on an RTX 5090.

---

## 1. Scope

### In scope

- V4L2 capture from `/dev/video0` (sc0710), 4K60 HDR and SDR.
- Native Vulkan rendering and HDR presentation on Wayland/Hyprland.
- Low-latency A/V playback from the capture card.
- Optional NR at a configurable working resolution (default 1080p).
- Optional MFG at 2X/3X through NVIDIA VFX SDK VFG (final-frame video interpolation).
- One TOML config file under `~/.config/NRViewer/`.
- Keyboard-only minimal controls; no settings UI.

### Explicitly out of scope

- Recording, screenshots, virtual camera, OBS output.
- Media-file playback, seek/transport, subtitles, OSD.
- Veyra's Beauty, color grading, LUTs, dual-SR chains, HUD lock.
- Windows/D3D12 code or a Windows VM.
- Redistribution of NVIDIA proprietary DLLs or models.

The Windows profile being reproduced is `chain-session.v1.vfg.beauty.dual-sr`:
4K60 P010 HDR capture, NR, VFG/MFG, Beauty and dual SR. This project keeps only
**NR + MFG + HDR + audio**; Beauty and dual SR are intentionally dropped.

---

## 2. Verified environment

Values below were read or measured on this machine, not assumed.

| Component | Value |
|---|---|
| GPU | GeForce RTX 5090, 32 GB, compute capability 12.0 |
| NVIDIA driver | 620.73.04 |
| Vulkan | 1.4.357; `VK_NV_optical_flow`, `VK_EXT_external_memory_dma_buf`, `VK_KHR_present_wait`, `VK_EXT_hdr_metadata` present |
| Capture card | Elgato 4K60 Pro MK.2, PCIe `12ab:0710`, `sc0710` driver `2026.11.28-1` |
| Capture node | `/dev/video0`, formats `YUYV` and `BGR3` only |
| Audio | ALSA card 0 `sc0710`; PipeWire source `alsa_input.pci-0000_05_00.0.stereo-fallback`, S16LE 2ch 48 kHz |
| Display | DP-3: MSI MPG272UX OLED, 3840×2160@240, HDR/bt2020 capable |
| Display 2 | DP-2: ASUS PB287Q, 3840×2160@60, SDR |
| Compositor | Hyprland 0.57.2, Wayland, HDR configured and working |
| OS | NixOS, kernel 6.18.65 |

### 2.1 Capture facts

The HDMI source is 4K60 HDR (BT.2020 / PQ). With the driver’s defaults
(`sw_tonemap=1`, `zero_copy=0`), the driver software-tonemaps to YUYV and only
sustains about **25.8 fps at 4K** — the CPU tonemap is the bottleneck, not PCIe.

Loading the driver with:

```text
sc0710 sw_tonemap=0 hdr_bgr24=1 zero_copy=1
```

changes the path to **native BGR24 HDR passthrough**:

```text
HDMI: 3840x2160p60
framesize: 24883200
req bytes/s: 1492992000 (1492 MB/s, BGR3 @ 60.00 fps)
colorimetry: BT_2020
eotf: HDR-PQ
color_deep: prefer=2 active_10bit=1 deliver=BGR24 mode=passthrough
```

Measured capture rate: **59.94 fps** over 1.49 GB/s, with
`--stream-mmap=8 --stream-count=2000` and no userspace copy.

Important details:

- P010 is now available on the MK.2 with the local driver patch: 10-bit 4:2:0,
  BT.2020/PQ/limited. BGR24 8-bit 4:4:4 remains available.
- `VIDIOC_ENUM_FMT` on the patched MK.2 driver exposes `YUYV`, `BGR3`, and `P010`;
  P016 is not implemented
  upstream. The driver README lists this as a known limitation.
- With `zero_copy=1`, the driver’s own stats for a `v4l2-ctl` client were
  `zc frames: 0 direct, 295 copied` — v4l2-ctl’s buffers were too fragmented for
  direct DMA. The 59.94 fps result therefore used the copy path. Direct DMA needs
  application-owned, sufficiently contiguous buffers (hugepages/DMABUF) and is
  still an implementation item.
- `zero_copy=1` is a strict single-client mode. If another application (OBS,
  Discord, browser) must capture simultaneously, use `zero_copy=0`.
- BGR24 at 4K60 is 1.49 GB/s. The driver has a known 4K60 DMA tearing/frame-shift
  issue under load. Long-run stability is an acceptance gate, not a proven fact.

### 2.2 DLSS-G / MFG facts

NVIDIA’s public DLSS SDK ships Linux Vulkan runtimes:

```text
lib/Linux_x86_64/rel/libnvidia-ngx-dlssg.so.310.9.16
lib/Linux_x86_64/rel/libnvidia-ngx-dlss.so.310.9.16
lib/Linux_x86_64/rel/libnvidia-ngx-dlssd.so.310.9.16
```

A headless Vulkan probe (`ngx_probe` from `dlssg-open`, built against the SDK)
reported on this machine:

```text
SuperSampling_Available=1 FrameGeneration_Available=1
NeedsUpdatedDriver=0 FeatureInitResult=0x1 MultiFrameCountMax=5
create DLSS-G feature: 0x1
evaluate frame 0/1/2: 0x1
```

A second probe at **3840×2160, `R16G16B16A16_SFLOAT`, HDR flag on**, generated
five interpolated frames per source frame:

```text
evals ok=150 bad=0 sourceFrames=30
avgSourceFrameMs=4.086 avgPerInterpMs=0.817
```

So the API supports **6× total output** (5 generated frames) and the 5090 has
plenty of headroom for 4K60 input at 4×. These measurements used zero motion
vectors and synthetic images; real NVOF flow, HDR correctness, and image quality
still need end-to-end validation.

`NVPRESENT_ENABLE_SMOOTH_MOTION=1` exists as a driver-level 2× fallback, but it is
a competing technology to native DLSS-G and should not be enabled at the same
time. It is a fallback only.

### 2.3 NR facts

NVIDIA does not publish a Linux `libnvidia-ngx-dlssnr` runtime. The only working
Linux route found is `DLSS5VKLayer` (AGPL-3.0), which runs NVIDIA’s Windows
`nvngx_dlssnr.dll` in a Wine/Proton helper process and exchanges frames over
shared memory / DMA-BUF.

On this machine, using `DLSS5VKLayer 0.3.2-1`, system Wine 11, and the
`nvngx_dlssnr.dll` from the local Veyra 2.2.2 `nr-original` runtime:

```text
[ngx] VULKAN_Init_Ext(ver=0x14) -> 0x1
[ngx] VULKAN_CreateFeature(18) pass 0 -> 0x1
[ngx] STATUS: Feature=18 created=true path=vulkan-snippet
[mvec] NV optical flow enabled
[helper] neural ready
```

Measured per frame:

| Resolution | Flow | Feature 18 eval | Total |
|---|---:|---:|---:|
| 950×1037 | 4.3–5.5 ms | 8.4–9.8 ms | 9.0–12.1 ms |
| 3840×2160 (fullscreen) | 19.5–22.4 ms | 26.6–29.7 ms | 29.0–35.7 ms |

This matches Veyra’s own design: its `Realtime`/`Auto` NR size policy caps the
working height at **1080p**, with native 4K NR as an optional expensive mode.
Veyra’s order is **NR → SR → FG**; NR at 4K60 source rate is not viable on this
class of GPU, and 4K NR at ~30 ms cannot feed a 60 fps chain.

The helper’s present-time architecture is a constraint: it applies NR to a
swapchain image. To run NR at 1080p before MFG, the viewer needs an in-graph NR
bridge, not the stock present layer (see §4.4).

### 2.4 Display / HDR facts

DP-3 reports hardware `hdr: yes`, `bt2020: yes`, `vrrCapable: yes`; Hyprland is
running with HDR configured and the user confirms HDR works. The application still
has to identify its surface as PQ/BT.2020; a plain 8-bit Vulkan swapchain would be
treated as SDR by the compositor.

Hyprland supports color-management presets and `wp_color_manager_v1`; the user
also has an HDR passthrough toggle based on `cm_fs_passthrough`. The app should
support both the protocol path and the fullscreen passthrough path.

### 2.5 Audio facts

The PipeWire source exists and advertises S16LE 2ch 48 kHz. End-to-end capture,
A/V sync, and underrun behavior were **not** tested. Audio is a separate DMA
channel on the card and starts/stops with video by default; `keep_audio_alive` is
not required for this viewer because video is always streaming.

---

## 3. Feasibility summary

| Capability | Status | Notes |
|---|---|---|
| 4K60 HDR capture | **Works** with `sw_tonemap=0 hdr_bgr24=1 zero_copy=0` and P010 | 60 fps measured; 10-bit 4:2:0 BT.2020/PQ |
| 4K60 SDR capture | Works | YUYV, but default software tonemap drops to ~26 fps |
| HDR presentation on Hyprland | Works for the user | Need `wp_color_manager_v1` or `cm_fs_passthrough` in the app |
| Capture audio | Present in PipeWire | Needs end-to-end validation |
| NVIDIA VFX VFG 2X/3X | **Works** | Linux wheel + model; 4K RGB10A2, VFG High ≈8–9 ms/intermediate |
| Native Vulkan DLSS-G 2X/3X | Legacy research | Replaced by VFG; kept out of the active path |
| NR at 1080p | **Works** via DLSS5VKLayer/Wine | ~9–10 ms/frame |
| NR at 4K | Works, but ~30 ms/frame | Not 60 fps; optional |
| NR → MFG in one graph | **Not available off the shelf** | Requires an NR bridge; main engineering risk |
| Lowest-latency zero-copy | Partially proven | Copy path at 60 fps; direct DMA still to do |
| P010 10-bit HDR | **Works on MK.2** | Patched sc0710 branch; host unpack from packed 10-bit wire |

**Bottom line:** the viewer, HDR, audio, and MFG are buildable now. NR is
buildable with a third-party AGPL/Wine helper. The only feature that needs new
integration code is **1080p NR before 4K MFG**.

---

## 4. Architecture

### 4.1 Stack

| Layer | Choice | Reason |
|---|---|---|
| Language | C++20 | Matches Veyra’s engine vocabulary; direct Vulkan/NGX APIs |
| Build | CMake + Ninja + Nix flake | Reproducible on NixOS; optional non-Nix build |
| Window/display | Wayland directly (`xdg-shell`, `wp-color-management-v1`, `wp-presentation`, `wp-viewporter`) | Vulkan WSI does not expose HDR color management; SDL/Qt would hide the surface |
| GPU | Vulkan 1.4, one NVIDIA device | Native DLSS-G is Vulkan; avoids D3D12/vkd3d |
| Capture | V4L2 (`libv4l2` ioctls directly) | No GStreamer/FFmpeg buffering; explicit DMABUF import |
| Audio | PipeWire (default), ALSA fallback | Low latency; card is already a PipeWire source |
| NR | DLSS5VKLayer helper (Wine) at 1080p | Only route to exact Feature-18 NR on Linux |
| MFG | NGX Vulkan DLSS-G `310.9.16` | Native, official; 2X/3X exposed |
| Motion | `VK_NV_optical_flow` | Hardware flow; no CUDA dependency |
| Config | `toml++` | Readable single file |

Not chosen: Qt/QML (no UI needed), SDL (no HDR color-management surface),
GStreamer/mpv (buffering and no NGX access), CUDA-only (unnecessary for DLSS-G;
TensorRT only if a native NR fallback is added).

### 4.2 Pipeline

```mermaid
flowchart LR
  src[HDMI source<br/>4K60 HDR] --> card[Elgato 4K60 Pro MK.2]
  card --> cap[sc0710 V4L2<br/>BGR24 PQ 4K60]
  cap -->|DMA-BUF import or staging| color[Color pass<br/>PQ/BT.2020 → FP16 linear]
  color --> nr[NR 1080p<br/>DLSS5 helper]
  nr --> up[Upscale<br/>1080p → 4K]
  up --> flow[NVOF 4K / 4x4 grid]
  flow --> mfg[DLSS-G MFG<br/>2X/3X at 4K]
  mfg --> pace[Frame pacer]
  pace --> present[Wayland HDR10<br/>10-bit PQ]
  card --> audio[ALSA/PipeWire<br/>48k stereo]
  audio --> clock[Audio clock]
  clock --> pace
```

Frame order is deliberately **NR → upscale → MFG**. The alternatives are worse:

- MFG → NR runs NR at the output rate (up to 240 fps) — impossible.
- NR after MFG would also let the model see interpolation artifacts as real
  detail.

### 4.3 Capture path

- Enumerate `/dev/video0`; choose `BGR3` when the source is HDR and the driver is
  in passthrough mode, otherwise `YUYV`.
- Read V4L2 `colorspace`, `xfer_func`, `quantization`, `ycbcr_enc`; do not assume
  BT.709. BGR24 HDR reports BT.2020 / SMPTE2084 / limited range on this driver.
- Request 8 buffers. Two modes:
  1. **DMABUF import (preferred):** export the V4L2 buffers with `VIDIOC_EXPBUF`,
     import into Vulkan with `VK_EXT_external_memory_dma_buf` +
     `VK_KHR_external_memory_fd`. If the driver supports direct DMA into
     app-owned memory, allocate 8 large/contiguous DMABUFs (hugepages if
     possible), queue them with `V4L2_MEMORY_DMABUF`, and import the same memory
     in Vulkan. This is the true zero-copy path.
  2. **Staging fallback:** `mmap` buffers; copy the current image into a Vulkan
     staging buffer or a persistent linear image. At 1.49 GB/s this is expensive
     but measured to keep 60 fps.
- Poll with `select`/`poll`; dequeue, record the driver timestamp
  (`CLOCK_MONOTONIC`), submit, requeue. Never hold more than 4 buffers in flight.
- Handle `V4L2_EVENT_SOURCE_CHANGE` and `V4L2_EVENT_CTRL` (HDR mode change):
  tear down the graph, renegotiate format, reset NGX/NR history, recreate.
- If `BGR3` is unavailable or the driver is still tonemapping
  (`/proc/sc0710-state` shows `mode=sw-tonemap`), warn and fall back to SDR YUYV;
  do not silently claim HDR.

Preflight checks at startup:

```text
/sys/module/sc0710/parameters/sw_tonemap   expected 0 for HDR
/sys/module/sc0710/parameters/hdr_bgr24    expected 1
/sys/module/sc0710/parameters/zero_copy    advisory
V4L2 enumeration + /proc/sc0710-state
```

The app cannot change module parameters. Document the recommended
`boot.extraModprobeConfig` / `modprobe` line.

### 4.4 NR bridge (the main integration risk)

The stock DLSS5VKLayer is a present-time Vulkan layer. It captures the swapchain
image, encodes a proxy, hands it to the Wine helper, and composes the result back.
That is fine for a game, but for this viewer it would force NR at the final 4K
swapchain size (~30 ms, ~33 fps), not the required 1080p.

The target design is a small **NR service**:

```text
App (Vulkan) ── DMABUF/FP16 ──► NR bridge (AGPL helper client)
                                  │ shared memory / DMA-BUF
                                  ▼
                            dlssnr_helper.exe under Wine
                                  │ Feature 18 + NVOF
                                  ▼
App ◄──── composed 1080p FP16 ────┘
```

Implementation options, in order of preference:

1. **Reuse DLSS5VKLayer’s Linux-side capture/composition and its Windows helper**
   as a separate bridge process. It already implements the shared-memory protocol,
   DMA-BUF transport, HDR float proxy, motion-vector generation, composition, and
   fail-open. The bridge runs at a fixed 1080p and is invoked from the app’s graph
   before upscaling. This gives exact Veyra/DLSS-5 NR. The layer is AGPL-3.0;
   keeping the bridge as a separate executable avoids linking it into the viewer,
   but the bridge itself and its distribution must comply with AGPL.
2. **Present-layer fallback:** install DLSS5VKLayer normally, let NR run at the
   swapchain size. Acceptable for 4K30 or 1080p output; not for 4K60 + MFG.
3. **Native TensorRT NR fallback:** user-supplied ONNX/engine at 1080p. Not
   Veyra-equivalent, but no Wine/AGPL/proprietary DLL. Keep the `NrBackend`
   interface pluggable so this can be added later.

NR configuration:

- Working resolution: `1080p` default, `1440p` optional, `4K` optional with a
  warning. The app runs NR at that size, then upscales to the display size.
- HDR: pass FP16 linear (paper white = 203 nits) to the helper, as the layer does.
- Fail-open: if the helper is missing, DLL missing, Wine fails, or Feature 18
  fails, log the reason and present without NR. Never block playback.
- The Windows DLL is **not** redistributed. `nvngx_dlssnr.dll` is loaded from a
  user-configured path (default: the local Veyra portable runtime).

### 4.5 MFG / DLSS-G

- Load `libnvidia-ngx-dlssg.so.310.9.16` from the SDK runtime directory; NGX
  core (`libnvidia-ngx.so.1`) comes from the driver. NGX is told both the
  runtime path list and a writable application-data path.
- `NVSDK_NGX_VULKAN_Init_with_ProjectID` with a generated project UUID; create
  `NVSDK_NGX_Feature_FrameGeneration`.
- Query caps: `FrameGeneration_Available`,
  `NVSDK_NGX_DLSSG_Parameter_MultiFrameCountMax` (= 5 here).
- Backbuffer/output: `VK_FORMAT_R16G16B16A16_SFLOAT`, `colorBuffersHDR=1` for HDR;
  `VK_FORMAT_A2B10G10R10_UNORM_PACK32` is the SDR/10-bit fallback.
- Motion: `VK_NV_optical_flow` at 4K input, 4×4 grid (960×540 output on this
  driver). The driver exposes BGRA8 input; the flow-input compute pass writes an
  unformatted storage image so the view's channel order is respected. Convert
  `SFIXED5`/float flow to `R16G16_SFLOAT`, bilinearly upscale to 4K, apply a
  0.5 px dead zone. Depth is a cleared `D32_SFLOAT` image (far plane) because
  video has none. Identity camera matrices; `cameraMotionIncluded=true`; reset on
  the first generated frame, resolution change, or mode change.
- For each source frame, call `NGX_VK_EVALUATE_DLSSG` `N-1` times with
  `multiFrameCount=N`, `multiFrameIndex=1..N-1`, each writing to its own output
  image. Native presents `N-1` generated frames then the source; 2X and 3X are
  exposed. The hardware caps at 5 generated frames, but 2X/3X is the target here.
- `reset` on the first frame, format change, resolution change, scene cut, or
  device loss.
- MFG requires the next real frame before generating intermediates, so it adds
  one source-frame latency by construction. That is a smoothness/latency
  trade-off, not a bug. Config can disable it for the lowest latency.

### 4.6 Frame pacer

MFG output must be presented at the display cadence, not dumped as fast as
possible.

- Target output rate = compositor refresh (240 Hz on DP-3), capped by
  `source_fps × (N+1)`.
- For a 60 fps source and 240 Hz display, 3X (2 generated) is the fixed target;
  the current implementation exposes 2X and 3X. A 60 Hz surface with mailbox/FIFO
  drops generated frames, so the display must run above the source rate.
- Queue per source: real frame + N generated frames. Schedule at
  `source_pts + k/output_hz` using `VK_KHR_present_wait` / `wp_presentation`
  feedback.
- If the GPU or compositor is late, drop **generated** frames first; never delay
  or drop the new real frame behind old generated ones.
- Bounded queues (3–4 source frames max); drop stale frames with a counter.
- Audio is not resampled for MFG; only video frames are generated.

### 4.7 Audio

- Default `pipewire`: create a capture stream targeting the sc0710 source,
  `PW_KEY_NODE_LATENCY` around 128–256 frames at 48 kHz, no resampling unless
  needed. Ring buffer 4 periods.
- Fallback `alsa`: `hw:0` capture, 48 kHz S16 stereo, 2–3 periods of 128–256
  frames; direct access may conflict with PipeWire, so document stopping the
  PipeWire source.
- Clock: audio is the master. Read the audio presentation timestamp
  (`pw_time` / `snd_pcm_status_get_htstamp`) on the monotonic clock; schedule
  video relative to it with `audio.delay_ms` (default ~20 ms) and
  `audio.av_offset_ms` for manual trim.
- Drift: if video leads/lags by more than a threshold over a window, adjust the
  video hold time by a small amount or insert/drop one frame; do not silently
  fabricate PTS.
- Volume: software gain in the ring (default 0.3, matching the Windows profile).
- If audio fails: continue video, log once, never stall the GPU on audio.

### 4.8 HDR presentation

- Internal working space: FP16 linear, BT.2020 primaries, paper white 203 nits.
- Capture BGR24: treat as BT.2020 RGB with PQ transfer; inverse PQ + scale to
  linear. Respect V4L2 limited/full range (the driver reports limited; verify a
  test frame before locking this).
- Output HDR: 10-bit `A2B10G10R10_UNORM_PACK32` swapchain with PQ encoding;
  set a `wp_color_manager_v1` image description with BT.2020 primaries, ST2084
  transfer, reference/mastering luminance from config (default 1000 nits,
  0.0001 min). Also request `VK_COLOR_SPACE_HDR10_ST2084_EXT` and
  `VK_EXT_hdr_metadata` where available.
- If `wp_color_manager_v1` is unavailable but the compositor is in
  `cm_fs_passthrough` mode, present PQ directly in the 10-bit swapchain and
  document that the app relies on the passthrough setting.
- SDR fallback: BT.2390 (or Reinhard) tonemap to sRGB, 8-bit swapchain.
- Do not present SDR-coded pixels on an HDR surface without setting the color
  description; that is the washout/oversaturation failure mode.

### 4.9 Present / latency

- Swapchain: 3 images, 10-bit HDR, fullscreen on the configured output.
- Present mode:
  - `mailbox` default (no tearing, bounded queue).
  - `immediate` optional for lowest latency with a Hyprland tearing rule.
  - `fifo_relaxed` optional for VRR.
- VRR: request fullscreen + VRR in Hyprland; with MFG, output cadence is governed
  by the pacer, not the source.
- Measure capture→present, not glass-to-glass:
  - V4L2 buffer timestamp at dequeue.
  - GPU timestamps per pass.
  - `wp_presentation` feedback for actual scanout.
  - Count drops, late generated frames, and audio underruns.
- Estimated budget (not measured end-to-end):

  | Stage | Estimate |
  |---|---:|
  | HDMI in → DMA/IRQ | 1 source frame (16.7 ms at 60) + <1 ms |
  | dequeue → first GPU submit | <1 ms |
  | color + upscale | 0.3–1 ms |
  | NR 1080p | 9–10 ms |
  | NVOF 4K input, 960x540 flow | overlapped; total MFG render ~7 ms/source on this machine |
  | MFG 4K, 4× | ~4 ms |
  | present/compositor | 4–17 ms depending on direct scanout |
  | **without MFG** | ~35–50 ms pipeline |
  | **with MFG** | +1 source frame (16.7 ms at 60) |

  These are budget estimates from component measurements, not a verified
  glass-to-glass latency. The acceptance step measures them.

### 4.10 Threads and ownership

- **Capture thread:** V4L2 poll/dequeue/timestamp/requeue; owns capture buffers.
- **Audio thread:** PipeWire/ALSA callback; pushes into a lock-free ring.
- **GPU thread:** records command buffers, runs NR/MFG, submits, presents; owns
  the frame ring and semaphores.
- **Wayland/event thread:** window events, output changes, keyboard.
- Synchronization: timeline semaphores for capture→color→NR→MFG→present; one
  fence per in-flight source frame. No CPU waits inside the render loop.
- Memory: VMA for images; external-memory imports for DMABUF; persistent NR/MFG
  history; allocate per resolution and rebuild on change.

---

## 5. Configuration contract

Location: `~/.config/NRViewer/config.toml` (created with comments on first run).
Logs/state: `$XDG_STATE_HOME/NRViewer/` (fallback `~/.local/state/NRViewer/`).

```toml
[capture]
# /dev/video0 or a by-path link. Empty = first sc0710 node.
device = "/dev/video0"
# auto | bgr24 | yuyv | p010
# auto prefers BGR24 when the driver reports HDR passthrough.
format = "auto"
width = 0          # 0 = source timing
height = 0         # 0 = source timing
fps = 0            # 0 = source timing
buffers = 8
# Process every Nth delivered buffer. 2 halves the app-side copy/conversion/MFG
# work for a 30 fps game in a 60 Hz PS5 signal; the card DMA stays at 60.
decimate = 1
zero_copy = true   # only effective if the module was loaded with zero_copy=1
hdr = "auto"       # auto | on | off
# limited | full | auto (V4L2 says limited on the current BGR24 HDR path)
quantization = "auto"

[audio]
backend = "pipewire"   # pipewire | alsa | none
# PipeWire source name; empty = match the sc0710 source
source = ""
alsa_device = "hw:0"
delay_ms = 20
av_offset_ms = 0
volume = 0.30

[display]
output = "DP-3"        # connector name; empty = compositor primary
fullscreen = true
hdr = "auto"           # auto | on | off
refresh = 240          # 0 = compositor current
present = "mailbox"    # mailbox | immediate | fifo_relaxed | fifo
vrr = true
# HDR metadata used when the source has no mastering info
mastering_nits = 1000
paper_white_nits = 203
tonemap = "bt2390"     # SDR fallback: bt2390 | reinhard | none

[neural]
enabled = true
backend = "dlss5-helper"   # off | dlss5-helper | tensorrt
# NR working resolution. 1080p is the real-time default; 4K is ~30 ms/frame.
size = "1080p"             # 1080p | 1440p | 4k | source
dll = ""                   # nvngx_dlssnr.dll path; empty = discover local Veyra
helper = ""                # dlssnr-helper path; empty = PATH/discovery
runner = ""                # wine/Proton runner path; empty = auto
preset = "natural"         # native | natural | cinematic
intensity = 1.0
# Per-pass overrides can be added later; keep the first version single-pass.

[mfg]
backend = "ngx-dlssg"      # off | ngx-dlssg | smooth-motion
mode = "auto"              # off | auto | fixed
multiplier = 4             # 2..6 when fixed; auto = output_hz / source_hz
flow = "4k"                # 4K input, 4x4 NVOF grid
# Drop generated frames rather than delaying a real source frame.
late_policy = "drop-generated"

[stats]
log_interval_s = 5
overlay = false

[keys]
quit = "Escape"
fullscreen = "F11"
toggle_neural = "n"
cycle_mfg = "m"
cycle_hdr = "h"
```

Validation rules:

- Unknown keys are errors in strict mode, warnings otherwise; log the file line.
- Invalid values fall back to defaults with a logged warning; never crash.
- `mfg.backend = "ngx-dlssg"` requires `FrameGeneration_Available=1`; otherwise log
  and continue with `off`.
- `neural.backend = "dlss5-helper"` requires the helper, Wine runner, and DLL;
  otherwise fail-open to no NR.
- `capture.hdr = "on"` requires driver `sw_tonemap=0` and a BGR24/PQ source;
  otherwise log a clear error and switch to SDR.

---

## 6. Build and runtime

### 6.1 Nix flake

```
NRViewer/
  flake.nix                 # package + devShell + app
  CMakeLists.txt
  src/
    main.cpp
    app/                    # lifecycle, config, hotkeys
    platform/wayland/       # window, outputs, color management, presentation
    capture/                # V4L2, DMABUF import
    audio/                  # PipeWire + ALSA backends
    gpu/                    # instance/device, swapchain, VMA, shaders
    pipeline/               # color, NR, upscale, NVOF, DLSS-G, pacer
    util/                   # log, clock, stats, TOML
  shaders/                  # GLSL compute
  runtime/                  # generated/copied NGX runtime (not git)
  third_party/              # SDK headers fetched at build time
  config.example.toml
  docs/ARCHITECTURE.md
```

Dependencies:

- Vulkan loader/headers, `glslc`/shaderc, VMA, `toml++`.
- Wayland client, `wayland-protocols`, `wayland-scanner`, xdg-shell,
  `wp-color-management-v1`, `wp-presentation`, `wp-viewporter`.
- PipeWire (or ALSA), `libdrm`.
- NVIDIA DLSS SDK: headers + `libnvsdk_ngx.a` + Linux `libnvidia-ngx-dlssg.so.310.9.16`.
  Fetch/build-time dependency, not committed proprietary binaries.
- Optional NR: DLSS5VKLayer helper, Wine/Proton, user-supplied
  `nvngx_dlssnr.dll`.

NixOS driver options (document, do not set automatically):

```nix
hardware.sc0710.enable = true;
boot.extraModprobeConfig = "options sc0710 sw_tonemap=0 hdr_bgr24=1 zero_copy=1";
```

`zero_copy=1` is single-client; omit it if another app must capture at the same
time.

### 6.2 Runtime discovery

- Vulkan ICD: NixOS `/run/opengl-driver/share/vulkan/icd.d`.
- NGX runtime: `runtime/ngx/libnvidia-ngx-dlssg.so.310.9.16` relative to the
  executable, or `$XDG_DATA_HOME/NRViewer/ngx/`.
- NR helper: config path, then `dlssnr-helper` on `PATH`, then
  `~/.local/share/dlssnr`; DLL from config, then the local Veyra portable path.
- Wine: config runner, then `wine` on `PATH`, then a Proton compatibility tool.

### 6.3 Preflight output

At startup, log one block:

```text
capture: /dev/video0 BGR3 3840x2160@59.94 BT.2020 PQ limited
driver: sw_tonemap=0 hdr_bgr24=1 zero_copy=1
display: DP-3 3840x2160@240 HDR10 (wp_color_manager=yes)
audio: pipewire alsa_input... 48000 Hz 2ch
ngx: FG=1 MFGmax=5 runtime=310.9.16
nr: helper=ready model=feature18 size=1920x1080
mfg: auto multiplier=4 output=240Hz
```

If any optional feature fails, playback starts with the remaining features.

---

## 7. Build order / work packages

### M0 — spikes (before UI work)

1. **DMABUF import:** export a V4L2 buffer, import into Vulkan, sample it in a
   compute shader; measure copy vs direct.
2. **HDR present:** 10-bit PQ swapchain + `wp_color_manager_v1` on DP-3; verify
   against a test pattern and the compositor’s HDR state.
3. **NGX on live capture:** feed a captured frame into DLSS-G with NVOF; verify
   motion vectors and 2X/3X output cadence (hardware can generate up to five).
4. **NR bridge protocol:** send a 1080p FP16 frame to the helper and get a
   composed frame back outside a swapchain present.
5. **Audio clock:** PipeWire capture → ring → playback with timestamped video;
   measure drift.

Stop and re-plan if spike 1 or 4 fails.

### M1 — minimal viewer

- Flake/CMake skeleton, config parser, logging, Wayland fullscreen window.
- V4L2 capture (BGR24 HDR + YUYV SDR), DMABUF/staging, source-change handling.
- Color conversion and 4K presentation (no NR/MFG).
- PipeWire audio with volume and A/V offset.
- Preflight and SDR/HDR fallback.
- Acceptance: 4K60 HDR on DP-3, audio in sync, 30 min no crash.

### M2 — MFG

- NVOF at 4K with a 4×4 grid, BGRA8 input, flow conversion and dead zone.
- DLSS-G create/eval for 2X/3X at 4K FP16; cleared depth.
- Present generated frames then source; `G` cycles off/2X/3X.
- HDR MFG validation; latency stats.
- Status: implemented and running; acceptance at 240 Hz still needs the monitor
  configured above 60 Hz.

### M3 — NR

- NR bridge process (reuse DLSS5VKLayer helper/code) at 1080p.
- Integrate before upscale; reset on format/scene changes.
- Config for size/preset/intensity; fail-open.
- Acceptance: NR 1080p + MFG 4× at 4K60 with total GPU < 16.7 ms; no playback
  stall when helper is killed; HDR proxy correct.

### M4 — hardening

- Signal/HDR/SDR transitions, resolution changes, hotplug, device loss.
- Long-run memory/leak checks, 1 h and 8 h.
- Latency measurements with `wp_presentation`; document actual numbers.
- Config validation tests, clear errors, README/usage.

RQ items after M4: direct zero-copy DMA for P010, P010 mode 1 coverage,
NR 1440p/4K profile, refined flow.

---

## 8. Risks and decisions

| Risk | Severity | Mitigation |
|---|---|---|
| NR in-graph integration (AGPL/Wine helper, no swapchain) | High | M0 spike; keep `NrBackend` pluggable; fallback to no NR or present-layer NR at 4K30/1080p |
| P010 host unpack CPU cost | Medium | 4K60 uses ~1.2 cores; no zero-copy; allow BGR24 fallback |
| Direct zero-copy not achieved | Medium | 59.94 fps copy path already works; import exported DMABUFs; hugepages; measure latency |
| 4K60 BGR24 PCIe/DMA stability | Medium | Long-run test; lower to 4K30/1440p; driver `dma_resync` tuning |
| HDR surface color management | Medium | `wp_color_manager_v1`, fallback `cm_fs_passthrough`, final SDR tonemap |
| DLSS-G with synthetic MVs / no depth | Medium | NVOF + dead zone; zero depth; validate motion/occlusion; allow MFG off |
| MFG latency | Low | Document +1 source frame; default auto; easy off |
| Audio drift/underrun | Medium | Audio-master clock, ring, drift correction, `av_offset_ms`; test 1 h |
| NVIDIA/AGPL licensing | Medium | Personal use; do not redistribute DLLs; separate NR process; keep SDK download out of git |
| Driver module options not set | Low | Preflight warning + SDR fallback; document NixOS config |

Decisions taken (revisit only with new evidence):

1. **NR default 1080p**, matching Veyra’s real-time policy. 4K NR is opt-in.
2. **Capture HDR as P010 10-bit** on the patched MK.2 driver; BGR24 8-bit remains the stock fallback.
3. **MFG via native Vulkan DLSS-G**, not Smooth Motion/lsfg-vk; Smooth Motion is a
   2× fallback only.
4. **No Qt/UI**; direct Wayland + config + hotkeys.
5. **No Streamline**; direct NGX, as Veyra does.
6. **NR before MFG**; never run NR on generated frames.

---

## 9. Acceptance tests

1. **Capture/HDR:** 4K60 HDR BGR24 for 30 min; 0 capture drops, 0 tears, 0 Xid;
   recorded fps ≥ 59.9; `wp_presentation` shows 59.9–60.0 source cadence.
2. **SDR fallback:** source SDR → YUYV, colorspace BT.709, no HDR washout.
3. **Audio:** 48 kHz stereo; A/V offset within ±1 ms over 10 min; 0 underruns;
   volume matches config.
4. **MFG:** 4K60 → 4× at 240 Hz for 10 min; generated frames present in order;
   real frames never delayed behind stale generated frames; disable/enable
   without restart.
5. **NR:** 1080p NR + 4K upscale + 4× MFG; GPU time < 16.7 ms/source; kill the
   helper mid-run → video continues; HDR highlights preserved.
6. **Config:** malformed file logs the line and falls back; missing helper/DLL
   does not crash; unknown keys are reported.
7. **Mode changes:** HDR↔SDR, 4K↔1080p, source unplug/replug; NGX/NR reset and
   the graph rebuilds; no stale frame presented.
8. **Latency:** report measured capture→present p50/p95, with and without MFG/NR.
9. **Long run:** 8 h with NR+MFG; no GPU memory growth beyond a fixed budget; no
   device loss.

---

## 10. References

Local evidence:

- `/proc/sc0710-state`, `dmesg` during capture tests.
- `v4l2-ctl --list-formats-ext`, `--get-fmt-video`, `--get-parm`.
- `vulkaninfo --summary` and device extension list.
- NGX probes built from NVIDIA/DLSS + `dniminenn/dlssg-open`; results quoted in
  §2.2.
- DLSS5VKLayer 0.3.2-1 helper logs; results quoted in §2.3.
- Veyra source: `include/veyra/pipeline/ResolutionPlan.h` (NR realtime height
  1080p), `src/pipeline/EnhanceGraph.cpp` (NR → SR → FG order),
  `docs/NR_INFERENCE_REUSE_2026-11-07.md` (4K native NR cost).

Upstreams:

- NVIDIA DLSS SDK: https://github.com/NVIDIA/DLSS
- DLSS5VKLayer: https://github.com/bmitch87/DLSS5VKLayer
- dlssg-open (native Vulkan DLSS-G probe): https://github.com/dniminenn/dlssg-open
- sc0710 Linux driver: https://github.com/Nakildias/sc0710
- Hyprland color management: https://wiki.hypr.land/configuring/core/monitors/colors/

---

## 11. What “done” means for the first release

A single binary that:

- opens the Elgato 4K60 Pro MK.2 at 4K60,
- displays HDR (or SDR) fullscreen on DP-3 with capture audio,
- reads `~/.config/NRViewer/config.toml`,
- can toggle DLSS-G MFG 2X/3X with NVOF,
- can toggle DLSS 5 NR at 1080p,
- reports honest capture→present and per-pass GPU timings,
- degrades to plain playback when NR/MFG/HDR pieces are unavailable,
- has no editor, recording, OSD, or extra UI.
