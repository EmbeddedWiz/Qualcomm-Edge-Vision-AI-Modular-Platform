# Edge Vision

**Edge Vision** is a modular C++20 edge-AI workbench for the Qualcomm SoC family — developed
on the QCS6490 (Radxa Dragon Q6A, ARM64, Ubuntu 24.04) and intended to carry over to the
8000-, 9000- and 10000-series platforms. It is an R&D instrument, not a finished end
product: it captures video and sensor streams, runs neural inference on the Hexagon NPU
(HTP) through ONNX Runtime + the QNN Execution Provider, tracks objects with ByteTrack,
re-identifies people with OSNet, and exposes the whole pipeline in a Qt 6 desktop console
with per-frame latency tracing so that every claim can be measured.

**Purpose.** The project exists to probe hardware capabilities and take measurements —
latency, real-time behaviour, throughput, resource headroom, bottleneck structure — and
to search for the software configuration that fits the hardware. Once a viable
development vector is established, the result can be re-qualified and tuned for a
specific end task: everything unnecessary is cut away and the remaining path is optimised
for that task. Video is the first and most developed pipeline; the same frame-envelope
and measurement discipline is intended for other sensor classes (vibration, current,
acoustic, and others).

Application areas that such a tuned configuration can address (non-exhaustive):

- medicine and medical monitoring;
- logistics and warehouse operations;
- transport and traffic control;
- industrial process monitoring and predictive maintenance — vibration, current and
  acoustic sensors, intelligent noise analysis, not only vision;
- defence — from target tracking and surveillance to target designation;
- energy and utilities;
- agriculture;
- robotics and unmanned systems;
- safety, access control and perimeter monitoring.

This document is a **development guide**: it explains how the application is organised
inside, which methods and system approaches were used, how the modules talk to each
other, and how to build, run and extend the project. It intentionally contains no full
source listings — the code lives in the repository.

---

## Table of contents

1. [What it does](#1-what-it-does)
2. [Highlights](#2-highlights)
3. [Repository layout](#3-repository-layout)
4. [Architecture overview](#4-architecture-overview)
   - [4.1 Layering principles](#41-layering-principles)
   - [4.2 Architecture Decision Records](#42-architecture-decision-records)
   - [4.3 `core` — frame envelope and FrameBus](#43-core--frame-envelope-and-framebus)
   - [4.4 `input` — sources and InputManager](#44-input--sources-and-inputmanager)
   - [4.5 `inference` — YOLO, QNN, OSNet, ReID](#45-inference--yolo-qnn-osnet-reid)
   - [4.6 `tracking` — ByteTrack](#46-tracking--bytetrack)
   - [4.7 `apps` — headless probe and desktop application](#47-apps--headless-probe-and-desktop-application)
   - [4.8 GUI framework — the desk and its windows](#48-gui-framework--the-desk-and-its-windows)
   - [4.9 End-to-end frame flow](#49-end-to-end-frame-flow)
5. [Methods and system approaches](#5-methods-and-system-approaches)
6. [AI inference pipeline in detail](#6-ai-inference-pipeline-in-detail)
7. [Hardware platform and performance notes](#7-hardware-platform-and-performance-notes)
8. [Building](#8-building)
9. [Running the application](#9-running-the-application)
10. [Tests and validation tools](#10-tests-and-validation-tools)
11. [Configuration and persistence](#11-configuration-and-persistence)
12. [Extending the system](#12-extending-the-system)
13. [Known limitations and status](#13-known-limitations-and-status)
14. [Third-party work and licenses](#14-third-party-work-and-licenses)

---

## 1. What it does

- **Ingests** frames from CSI cameras (libcamera), USB/UVC cameras (V4L2), network streams
  (MJPEG / RTSP via GStreamer), video files (GStreamer on Linux / Qt Multimedia), image
  files (vendored stb_image), ONVIF-discovered IP cameras, and a built-in mock source.
- **Fans frames out** to any number of independent consumers through a broadcast,
  zero-copy frame bus with per-subscriber queues, drop policies and executors.
- **Detects** objects with YOLOv8n (int8 QDQ) running on the Hexagon HTP via ONNX
  Runtime + QNN EP, with a deliberate CPU reserve path and a boot-time fallback policy.
- **Tracks** detections with a faithful C++20 port of ByteTrack (Kalman filter XYAH,
  two-stage IoU + Hungarian association, track buffer, duplicate suppression).
- **Re-identifies** people with OSNet (w8a8, 512-d embeddings, HTP) and a persistent
  identity gallery (EMA, experimental multi-image, and the default V3 identity
  gallery) that separates the *track ID* from the stable *Object ID* across track
  loss, occlusion and looping video.
- **Visualises** everything in the Qt desktop console: video windows with detection overlays,
  target selection, a model/module panel, a source panel, a system-status monitor, a log
  console, percentile latency charts and a per-frame pipeline trace.
- **Measures** every stage of the pipeline with monotonic timestamps and presents
  p50/p95 distributions — and keeps the UI off the measurement path.

---

## 2. Highlights

| Area | What was built |
|---|---|
| Role | R&D workbench / validation bench for Qualcomm edge-AI capabilities: search for a viable software configuration on the hardware, then cut down and tune for a specific end task |
| Language / target | C++20, Linux ARM64 (Ubuntu 24.04), also builds on x86_64 Linux; Windows only as a development host (not a delivery target) |
| Compute core | Qt-free static libraries: `evision_core`, `evision_input`, `evision_inference`, `evision_tracking` |
| GUI | Qt 6 (≥ 6.4.2) static framework library `evision_gui` + desktop executable (`gui/demo/src/main.cpp`) |
| Inference | ONNX Runtime + QNN EP → Hexagon HTP, int8 QDQ YOLOv8n (945 nodes on HTP) and OSNet w8a8 |
| Tracking | ByteTrack C++20 port (MIT upstream, ported as-is, no Python runtime) |
| Memory model | Immutable `core::Frame` envelope, shared `shared_ptr` fan-out, DMA-BUF lease/pool with CPU degradation, zero-copy rule D-056 |
| Backpressure | Bounded per-subscription queues, `DropPolicy` (DropNewest / DropOldest / LatestOnly), `minInterval`, priority, frame filters |
| Concurrency | Per-subscription executors (`IExecutor`), GUI supplies a Qt event-loop executor; NPU sessions have strict single-thread contracts |
| Optimisation | Hand-written NEON kernels (YUV→RGB32, Bayer→RGB, OSNet preprocessing, RGB→NV12) each verified against a scalar reference |
| Methodology | Explicit architecture decisions, offline replay benches, trace hooks, A/B before flipping defaults |
| Testing | 16 registered `ctest` entries by default (plus `BroadcastChannel` when the broadcast flag is ON) — offscreen Qt, pixel/exact checks, QNN reload tests, replay/track benches |

---

## 3. Repository layout

```
Edge_Vision/
├── CMakeLists.txt              root build: Qt-free libraries + optional GUI (EV_WITH_GUI=OFF)
├── core/                       evision_core — Frame, FrameBus, SubscriptionOptions, IExecutor, IFrameSink
├── input/                      evision_input — InputManager, IInputSource, registry, MockSource, ImageSource
├── inference/                  evision_inference — YoloDetector, OsnetEncoder, ReIdRegistry, QnnRuntime, diagnostics
├── tracking/                   evision_tracking — ByteTracker, KalmanFilterXYAH, Hungarian assignment
├── apps/probe/                 evision_probe — headless no-Qt smoke/test executable
├── tests/                      core/input/inference/tracking tests (no Qt)
├── gui/                        optional Qt 6 subproject
│   ├── CMakeLists.txt          options: EVISION_BUILD_SOCIAL=ON, EVISION_BUILD_BROADCAST=OFF, EV_BUILD_TESTS=ON
│   ├── CMakePresets.json       linux-ubuntu24-release (GCC, RelWithDebInfo), windows-release (dev only)
│   ├── VERSION                 application version (MAJOR.MINOR)
│   ├── framework/              evision_gui static library
│   │   └── src/
│   │       ├── core/           FrameSource.h (GUI-local frame contract), QtExecutor.h
│   │       ├── theme/          Theme — dark HUD palette, fonts, object colours
│   │       ├── shell/          FramelessWindow, TitleBar, AppIcon
│   │       ├── workspace/      Workspace, WorkspaceWindow, WindowRegistry, SnapEngine,
│   │       │                   DeskLayoutStore, CollapsibleContent, HeaderExtrasProvider,
│   │       │                   TraceAttachable / TraceConnector
│   │       ├── video/          VideoView, VideoToolbar, FrameBusBridge, VideoMetrics,
│   │       │                   V4l2FrameSource, ImageFileFrameSource, VideoFileFrameSource,
│   │       │                   NetworkStreamFrameSource, GstRtspFrameSource, GstVideoFileSource,
│   │       │                   YuvConvert (NEON), BayerConvert (NEON), DecodePref, BigCoreAffinity
│   │       ├── video/social/   live web / HLS sources (behind EVISION_BUILD_SOCIAL)
│   │       ├── broadcast/      DeskCapture, VenusH265Encoder, RgbToNv12, GuiBroadcaster (behind flag)
│   │       ├── log/            LogView — postLog ingress, RowSpec, 5000-row ring
│   │       ├── monitor/        SystemStatusView, SystemMetrics (/proc, /sys, thermal, NPU/GPU, net)
│   │       ├── metrics/        LatencyMonitor, PercentileChartView, FrameTraceMonitor, PipelineTraceView
│   │       ├── input/          SourceControlView, HostProbe, OnvifDiscovery, OnvifStreamUri
│   │       ├── models/         ModelsView, DetectionsView, ReIdObjectsView
│   │       └── inference/      YoloFrameConsumer (detect → track → ReID worker stage)
│   ├── demo/src/main.cpp       evision_demo application wiring and CLI
│   └── tests/                  ctest suites + bench/probe tools (repeat_bench, track_bench, reid_replay, probes)
├── tools/                      quantize_yolo.py, qnn_probe.py, reid_gallery_bench.py
└── third_party/                stb_image + staged ONNX Runtime (+ onnxruntime-qnn) — self-skips when absent
```

Model artifacts (`models/yolov8n_int8_qdq.onnx`, OSNet ONNX, QNN runtime libraries) are
**not** committed to the repository; they are staged on the device (see §8).

---

## 4. Architecture overview

### 4.1 Layering principles

```
┌──────────────────────────────────────────────────────────────────────────┐
│  evision_demo  (Qt 6 executable: CLI parsing, wiring, desk, lifecycle)   │
├──────────────────────────────────────────────────────────────────────────┤
│  evision_gui   (Qt 6 static lib: window system, views, sources, bridge)  │
│     └── FrameBusBridge  ──adapts core::Frame  ──► GUI Frame/QImage       │
├───────────────┬──────────────────────────────────────────────────────────┤
│ evision_input │ evision_inference            │ evision_tracking           │
│ InputManager  │ YoloDetector   (ORT/QNN/HTP) │ ByteTracker (CPU)          │
│ sources       │ OsnetEncoder   (ORT/QNN/HTP) │ KalmanFilterXYAH           │
│               │ ReIdRegistry   (gallery)     │ Assignment (Hungarian)     │
├───────────────┴──────────────────────────────────────────────────────────┤
│  evision_core  (Qt-free): Frame envelope, FrameBus, Subscriptions,       │
│                            Executors, DropPolicy, SourceEvents            │
└──────────────────────────────────────────────────────────────────────────┘
```

Non-negotiable rules that shape the code:

1. **The compute core is Qt-free** (ADR-001). `core`, `input`, `inference`, `tracking`
   compile and test without Qt; the GUI is an optional wrapper (`EV_WITH_GUI`, OFF by
   default at root; the `gui/` subproject enables it when configured directly).
2. **One module = one directory = one CMake target** (ADR-005).
3. **Frames are immutable envelopes** shared by `shared_ptr`; consumers never own the
   pixel buffer copying is forbidden in pixel hot paths (D-056 zero-copy rule).
4. **The bus is broadcast, not a pipeline manager** (ADR-003/ADR-004): there is no central
   `FrameManager` with stage-to-stage queues. Every consumer subscribes independently
   and gets its own queue, thread/executor, rate and drop policy.
5. **No heavy compute on the GUI thread** (D-042). Inference workers run on the
   subscription executors; results reach the UI only through queued Qt signals.
6. **Fail loud, never silent** for the NPU path: the QNN backend refuses to start if the
   device is unavailable or the graph is not placed on the HTP; CPU is an explicit
   backend, not a hidden fallback (the boot policy may fall back with a logged reason,
   see §5).

### 4.2 Architecture Decision Records

The architecture decisions are summarised here (ADR-000 … ADR-014):

| ADR | Decision |
|---|---|
| ADR-000 | Module naming: `input/` + `InputManager` (legacy names like `VideoSource`, `SourceManager` are forbidden) |
| ADR-001 | Qt-free compute core (`core/`, `input/`) |
| ADR-002 | Immutable `core::Frame` envelope: buffer variant (CPU / DMA-BUF), geometry, `PixelFormat`, `ColorSpace`, `ColorRange`, `sequenceNumber`, `timestampNs`, `publishedNs`, `sourceId`, `sourceEpoch`, `contentSerial` |
| ADR-003 | Broadcast fan-out: one `shared_ptr<Frame>` delivered to all subscribers |
| ADR-004 | No `FrameManager`, no central frame queue |
| ADR-005 | Module = directory = CMake target |
| ADR-006 | Decoders: stb_image vendored behind a decoder seam; GStreamer / Venus preferred for video |
| ADR-007 | DMA-BUF: lease/pool model with explicit degradation to CPU copies when leases are unavailable |
| ADR-008 | Per-subscriber frequency control (throttling) is the normal operating mode |
| ADR-009 | Linux is the target platform; Windows is a dev host only |
| ADR-010 | Registry with 3 live online sources + video + image kinds, single active source at a time |
| ADR-011 | Backends: CSI → libcamera, USB → V4L2, IP → network/GStreamer |
| ADR-012 | stb_image hidden behind a decoder interface |
| ADR-013 | Source events travel on the bus; the control plane is serialised |
| ADR-014 | Mono active stream only (one active source session) |

### 4.3 `core` — frame envelope and FrameBus

**`core::Frame`** (`core/include/evision/core/Frame.h`) is a plain Qt-free struct:

- buffer variant — either `CpuBuffer` (borrowed `data` + `size` + `owner`, bytes or
  external buffer) or `DmaBufBuffer` (fd, stride, plane offsets, lease handle);
- geometry and pixel description — width/height, `PixelFormat` (Gray8, RGB24, BGR24,
  RGBA32, BGRA32, NV12), `ColorSpace` (SRGB, BT601, BT709), `ColorRange`;
- identity and time — `sequenceNumber` (monotonic per source), `timestampNs` (capture),
  `publishedNs` (bus publish), `sourceId`, `sourceEpoch` (changes on every source
  re-open, so stale frames from an old session can never be confused with a new one),
  `contentSerial` (dedupe key of identical still content).

**`FrameBus`** (`core/include/evision/core/FrameBus.h`) is the only inter-module
transport:

- `publish(frame)` / `publishEvent(SourceEvent)` are non-blocking and broadcast:
  each subscriber gets the same `shared_ptr` to the immutable frame;
- `subscribe(sink, options)` returns a subscription; `SubscriptionOptions` carries
  `DropPolicy` { DropNewest, DropOldest, LatestOnly }, `minInterval`, `priority`,
  `queueDepth`, `maxHoldTime`, `allowCopy`, `frameFilter`;
- each subscription runs on an `IExecutor` (default: its own worker thread; the GUI
  passes a Qt event-loop executor via `QtExecutor`);
- `SourceEvent` travels in-band on the bus: `SourceEventKind` { EndOfStream, Error,
  Detached } — consumers learn about stream endings, errors and detach without a
  separate callback registry (ADR-013);
- `SubscriptionStats` reports delivered/dropped counters per cause: `droppedRate`
  (minInterval), `droppedPolicy` (queue policy), `droppedBusy` (executor busy),
  `filtered`, `queued`.

Why this shape: it decouples producers from consumers, makes adding a consumer a
one-line subscription, gives each consumer its own pacing (ADR-008) and keeps the
hot path allocation-free apart from `shared_ptr` control blocks.

### 4.4 `input` — sources and InputManager

`input/include/evision/input/`: `InputManager.h`, `IInputSource.h`, `InputTypes.h`,
`MockSource`, `ImageSource`.

- `IInputSource` is the abstract producer contract (open/start/stop, state, kind,
  backend). Sources publish frames to a bus sink.
- `InputManager` owns the registry of inputs and enforces the single-active-source
  rule (ADR-014). It serialises the control plane and emits source state changes.
- `InputKind` distinguishes live cameras, video files and images; the GUI's real
  camera/networking sources (`V4l2FrameSource`, `GstRtspFrameSource`,
  `NetworkStreamFrameSource`, `VideoFileFrameSource`, `ImageFileFrameSource`) live in
  `gui/framework/src/video/` because they depend on Qt/GStreamer, and adapt to the same
  `FrameBusBridge` seam.
- `MockSource` is deterministic test content; the real CSI path uses libcamera and the
  hardware route `imx219 → csiphy3 → csid0 → vfe0_rdi0 → /dev/video0` (stride 4112)
  validated on the QCS6490 target.

### 4.5 `inference` — YOLO, QNN, OSNet, ReID

All headers in `inference/include/evision/inference/` are Qt-free.

**`YoloDetector`** — YOLOv8/YOLO11 detector over ONNX Runtime:

- backends: `YoloConfig::Backend::Cpu` (ONNX Runtime CPU EP, explicit reserve) and
  `Backend::Npu` (QNN EP on Hexagon HTP, `qnnRoot` staging dir, `htpPerformanceMode`
  default `burst`);
- a single instance is **single-threaded by contract**: `detect()` runs on the
  FrameBus subscription worker that owns it, never concurrently — the HTP session
  must never execute two inferences at once;
- `load()` validates placement: `npuActive()` is true only when the graph assignment
  confirmed QNN nodes; `backendDescription()` reports provider + HTP/CPU node counts;
- preprocessing is letterbox (`letterboxFor`), decode and class-aware NMS (`decode`,
  public so model-free unit tests cover it); detection coordinates are in **source
  pixels** and carry the source `timestampMs` + `frameSequence` so a tracker can
  associate against the video timeline, not "now";
- NPU loading requires an **int8 QDQ** model (fp32/fp16 fail to load on this QNN
  build); the quantisation defect around `Concat_5` is fixed in `tools/quantize_yolo.py`.

**`OsnetEncoder`** — OSNet person re-ID encoder (Qualcomm AI Hub w8a8, MIT):

- input `uint8 [1,3,256,128]` NCHW raw RGB (normalisation is baked in the graph),
  output 512-d embedding (uint8 dequantised with the artifact scale, L2-normalised);
- `embedCrop()` crops from BGRA32, resizes (aspect-distorted as OSNet was trained),
  feeds the HTP and optionally reports separate `prepMs` (CPU resize) and `inferMs`
  (HTP run) so the live meter separates CPU from NPU cost;
- preprocessing has three implementations: `prepareInputScalar` (reference),
  `prepareInputNeon` (AArch64 fixed-point bilinear, cached rows, 16-wide NEON
  vertical pass, per-channel deviation ≤ 1 LSB vs scalar), and the dispatcher
  `prepareInput()` which chooses NEON on AArch64 and falls back to scalar elsewhere;
- time: HTP forward ≈ 2.6 ms; NEON prep ≈ 1.1 ms after optimisation (was 4.3 ms
  scalar, 3.8× faster).

**`ReIdRegistry`** — persistent identity gallery above the tracker:

- verdicts: `Matched` (cosine ≥ `matchThreshold`, default 0.65), `Uncertain`
  (`uncertainThreshold` 0.55 .. match — a **new** ID flagged for the UI), `New`.
  An embedding match is a similarity score, never proof of identity;
- three gallery representations, one shared gallery contract (TTL, cap/LRU, scoring):
  - **Ema** (default): one centroid per Object ID updated by EMA
    (`centroidAlpha` 0.6);
  - **MultiImage** (experimental, behind config): up to `prototypesPerId` immutable
    L2-normalised views per Identity; entry score = mean of top-K prototype cosines
    with a score prefilter; novelty/quality admission;
  - **V3 identity gallery** (default identity path): images (views) per identity
    admitted only on evidence — novelty, pose geometry (aspect change) or
    illumination (luma change) — never on a timer; provisional identities required
    before minting an ID (`v3ProvisionalObs`), adoption gates by evidence count
    (`v3AdoptSingleObsCos`, `v3AdoptTwoObsCos`), per-frame uniqueness, co-visibility
    tracking, duplicate merges (`v3MergeCos`), orphan-provisional absorption, and a
    hard memory budget (96 MB default) with evictions;
- identities are partitioned by `sourceId` (never match or learn across sources);
- dirty crops (edge-clipped/overlapping/degenerate) may match but never learn, with a
  score penalty (`v3DirtyMatchWeight`);
- lifecycle claims (`lifecycleClaims`, OFF by default, validated offline) let one
  Object ID have at most one live Track ID owner, with refusal counters — kept off in
  the default configuration until accepted;
- bench instrumentation: `setTraceHook()` exposes the gallery state before each
  decision so an offline replay can reproduce S0 exactly; the default path never sets it;
- thread-safe: the FrameBus worker observes, the GUI snapshots via `snapshot(nowMs)`.

**`QnnRuntime` / `RuntimeDiagnostics`** — staging and environment handling for the QNN
runtime (single QNN device in the process, park/resume; `ADSP_LIBRARY_PATH` must be
exactly the qnnRoot directory — see §7 traps).

### 4.6 `tracking` — ByteTrack

`tracking/include/evision/tracking/ByteTracker.h`:

- upstream ByteTrack (MIT, commit `d1bf0191…`) ported to Qt-free C++20 **as-is**:
  Kalman filter XYAH, IoU + Hungarian two-stage association (high-score detections
  first, then low-score), track buffer (`trackBuffer` 30 frames), duplicate
  suppression; no ReID inside the tracker and no mot20 mode;
- contract: input detections in source pixels (`tlwh`), score, class id, and the
  **source** `frameSequence` + `timestampMs`; skipped inference frames are predicted
  through so the motion model and buffer keep a real video timeline;
- output `Track` { `trackId`, box (Kalman-projected), score, classId, state
  Tentative/Tracked/Lost, trail of box centres }; removed IDs are retired and never
  re-issued;
- class-agnostic association (IoU only), class id rides the track for reporting;
- `trackInfos()` exposes exact state of every live track including Lost for lifecycle
  tracing (bench/phase-8A instrumentation);
- one instance per stream, `update()` on a single worker thread, `setConfig()`
  thread-safe.

### 4.7 `apps` — headless probe and desktop application

- **`evision_probe`** (`apps/probe`) — Qt-free CLI smoke: subscribes to a mock source
  and prints/looks up frames (`evision_probe --mock --frames 5` is a ctest entry).
- **`evision_demo`** (`gui/demo/src/main.cpp`) — the Qt application: parses CLI, builds
  the desk (workspace + windows from the registry), wires sources to windows, creates
  `YoloFrameConsumer`, restores persisted state (last active source, video loop flag,
  desk layout, column widths), enforces the single-instance lock
  (`QLockFile /run/user/1000/evision-demo.lock`, bypass `--allow-multi-instance`),
  and runs the Qt event loop.

### 4.8 GUI framework — the desk and its windows

`evision_gui` is a self-contained window system rather than a pile of widgets. Its
central pieces:

**Shell and theme** (`shell/`, `theme/`):
- dark HUD palette: background `#0A0E14`, panels `#11161F`, accent `#25E1C4`, plus
  per-object-type colours; `Theme` centralises fonts (console/mono) and metrics so
  every view paints consistently;
- `FramelessWindow` + `TitleBar`: custom frame, painted main chrome, drag/resize
  affordances handled in base classes (Wayland uses `QWindow::startSystemMove()`);
  leading menu button; unified 26 px header with an extras strip.

**Workspace** (`workspace/`):
- `Workspace` owns the desk; sub-windows are **floating windows drawn inside the main
  window** (no OS child windows, no `QDockWidget`/`QMdiArea`), managed by
  `WorkspaceWindow` (header, collapse, close chip, resize edges, cursor policy,
  `HeaderExtrasProvider` extras strip);
- `WindowRegistry` — factory registry: a `typeId` (e.g. `video`, `source`, `models`,
  `log`, `system`, `trace`, `pct`, `detections`, `reid`) resolves to a window
  factory; the menu is generated from open-window state (checkmark = state, icon = type);
- `SnapEngine` — snapping with 5–8 px thresholds to siblings and desk edges, including
  sibling snap and full-perimeter video ring;
- `DeskLayoutStore` — JSON persistence of window geometry/state; restore after
  `show()` + main rect with `normalGeometry`;
- `CollapsibleContent` — collapse leaves header height and buttons in place;
- `TraceAttachable` / `TraceConnector` — seam so any base window can host trace hooks.

**Two desk modes** — the central interaction model:
- **CONFIG (unlocked)**: windows are movable/resizable/snappable, list column bands
  are editable (drag dividers), the cursor reflects the affordance (body = arrow,
  edges = resize, free header = move, buttons = arrow; `WorkspaceWindow::chromeCursorAt`
  / `cursorFor()`), and the video desk is gated ("STREAM PAUSED" while the decoder is
  parked so desk edits never fight decoding);
- **WORKING (locked)**: windows are frozen, column bands hidden, hover cursor is the
  arrow everywhere, video runs; clicking inside a video window activates the window and
  the target reticle.

**Video** (`video/`, `video/social/`, `broadcast/`):
- `VideoView` — paints the current frame with overlays: YOLO boxes, ReID chips
  (`O:012 ✓ 0.87 #101` = Object ID, verdict/similarity, track ID), trails, Mono
  target reticle (XOR `CompositionMode_Difference` own 32 px reticle, BlankCursor);
- `VideoToolbar` — bottom control band (play/pause/stop, transport, Loop, seek, file
  open, snapshot ⊞ = visible area 1:1 PNG via internal grab, settings); Loop is
  persisted (`video/loop`) and `--video-loop` can only enable;
- `FrameBusBridge` — the zero-copy adapter between `core::Frame` and the GUI `Frame`
  (QImage wrapping borrowed bits with owner, timing stamps filled progressively:
  capture → grab → dequeue → convert → publish → delivered → shown);
- sources: `V4l2FrameSource`, `GstVideoFileSource`, `GstRtspFrameSource`,
  `NetworkStreamFrameSource` (MJPEG/HTTP), `ImageFileFrameSource`; decode preference
  HW/SW (`DecodePref`), own NEON `YuvConvert`/`BayerConvert` kernels, big-core
  affinity (`BigCoreAffinity`);
- `social/` (EVISION_BUILD_SOCIAL, default ON) — live web / HLS / YouTube-live capture
  in the Social video subtype with slow-network adaptive downgrade;
- `broadcast/` (EVISION_BUILD_BROADCAST, default OFF) — desk capture → NEON RGB→NV12
  → Venus H.265 encoder → RTP stage-1 channel (experimental, behind a flag).

**Panels and views**:
- `SourceControlView` (input/) — painted source tree (three kinds: online cameras,
  video file, image), scan, ONVIF discovery, credentials, Start/Stop/Pause/Apply in
  header, a 16 px `Name | State` column band in CONFIG (single draggable divider,
  width persisted in `source/colState`), wheel scroll with pinned row;
- `ModelsView` (models/) — model rows with a 16 px `[Model][Enabled][Backend]` band
  (drag, persisted, hidden in WORKING), runtime YOLO toggle;
- `DetectionsView`, `ReIdObjectsView` — per-frame detections table and ReID gallery
  snapshot (Object ID, observations, similarity, provisional "?", views, bytes);
- `LogView` (log/) — `postLog` ingress: QThread → `invokeMethod` queued postLog
  payload boundary, `RowSpec`, ring of 5000 rows, four filter chips (All = master
  reset, levels independent, last off → All), active row by identity;
- `SystemStatusView` + `SystemMetrics` — real data from `/proc`, `/sys`, thermal
  zones, NPU/GPU, network; one aggregate max temperature;
- `PercentileChartView` + `LatencyMonitor` — box-and-whisker latency distributions,
  zoom/pan, Clear→CSV, `--pct-shot`;
- `FrameTraceMonitor` + `PipelineTraceView` — per-stage timing (capture, queue,
  convert, inference, tracking, ReID, deliver, show) sampled into trace windows; a
  single view type with many instances and a live stage dropdown; mouse tracking is
  enabled so CONFIG hover cursors work (edges = resize, free header = move,
  body = arrow);
- `YoloFrameConsumer` (inference/) — the GUI-side inference stage (see §6).

**Measurement contour rule**: UI never sits on the measurement path; timestamps are
taken in the worker stages and carried inside `Frame`, metrics echo only through
`--metrics-echo`, no heartbeat lines are printed.

### 4.9 End-to-end frame flow

```
source thread            FrameBus                  subscription executor (worker)              GUI thread
─────────────            ────────                  ──────────────────────────────              ──────────
capture frame   ──►  publish(shared_ptr<Frame>) ──►  [video display sub]  FrameBusBridge ──► QImage paint (VideoView)
 (V4L2/Gst/CSI)      per-subscriber bounded        [consumer sub]       YoloFrameConsumer:
                      queue + DropPolicy                                  contentSerial dedupe
                                                                          YoloDetector.detect (HTP)
                                                                          ByteTracker.update (CPU)
                                                                          runReIdStage (OSNet HTP + gallery)
                                                                          stamp queueMs/readyMs/latencyMs
                                                                             │ QMetaObject::invokeMethod (queued)
                                                                             ▼ predictionReady ──► overlay, trace, tables
```

Notes:
- the display subscription and the inference subscription are independent; the
  inference worker runs at its own cadence (throttled/queue-policy configured), never
  blocking the display path;
- if the source is a still image, `contentSerial` stays constant so the consumer
  reuses the cached prediction instead of re-running the NPU on identical pixels;
- ByteTrack and the ReID stage consume the **source** stamps carried with the
  detection result, so a skipped frame predicts the tracker forward correctly.

---

## 5. Methods and system approaches

This section summarises the engineering methods that define the project — the "why"
behind the structure.

### 5.1 Qt-free core behind a Qt wrapper

All hot and platform logic (frame bus, input manager, detectors, tracker, ReID) is
compiled without Qt. Qt is used only for the GUI, the executors that integrate with the
event loop (`QtExecutor`), and the GUI-local `FrameSource` contract. Consequences:
unit tests and benches run headless; the compute library can be reused by another
frontend; Qt version churn cannot reach the core.

### 5.2 Broadcast bus + per-subscriber pacing instead of a pipeline manager

Rather than chaining stages through queues, every consumer subscribes to the same
immutable frames with its own options. Backpressure is explicit and local:

| Policy | Semantics | Typical use |
|---|---|---|
| `DropNewest` | keep the queue, refuse the newest frame when full | lossless-ish consumers that tolerate lag |
| `DropOldest` | overwrite the oldest queued frame | low-latency display |
| `LatestOnly` | queue depth 1 | strict real-time views |
| `minInterval` | throttle at subscribe time (frequency control, ADR-008) | slow models, meters |
| `frameFilter` | skip frames before enqueue (e.g. contentSerial) | still images, ROI-only stages |

`SubscriptionStats` counts drops per cause so a slow stage is visible instead of
silently stalling producers.

### 5.3 Zero-copy and DMA-BUF lease/pool

- `core::Frame` carries either a CPU buffer view or a DMA-BUF buffer (fd, stride,
  planes, lease). `CpuBuffer` has borrowed `data` + `owner` so the QImage can wrap the
  bits without copying;
- DMA-BUF buffers are leased from a pool (4 buffers on the CSI route, EXPBUF verified);
  when a lease cannot be retained, the policy degrades explicitly to a CPU copy rather
  than failing silently (ADR-007);
- the zero-copy rule D-056 bans `memcpy`/`QImage::copy()` on pixel hot paths; the
  only pixels that are converted are the conversions required by hardware formats
  (NV12 → RGB32, RAW10 → RGB32), implemented as NEON kernels with scalar references.

### 5.4 Strict concurrency contracts around the NPU

- one QNN device per process; a second `Ort::Session` on the same device works when
  it shares the environment; park/resume is a cheap toggle for handing the HTP between
  models;
- `YoloDetector` and `OsnetEncoder` are single-threaded by contract: one HTP inference
  at a time, called from the subscription worker that owns them;
- the GUI never touches detectors/encoders directly — it only receives `predictionReady`
  payloads via queued signals (D-042);
- worker threads are pinned to the A78 big cores (`BigCoreAffinity`): the A55 cluster is
  8–9× slower for these kernels and would only add latency.

### 5.5 Fail-loud NPU, explicit CPU reserve, boot policy

- `Backend::Npu` loads only when the QNN EP creates a device and the graph is placed
  on the HTP (945 of 949 nodes for YOLOv8n); otherwise `load()` fails loudly with the
  reason;
- `Backend::Cpu` is an explicit reserve (≈ 200 ms vs ≈ 21–30 ms on HTP);
- the GUI boot path records whether the backend was explicitly requested and retries
  the NPU; a wedge could otherwise silently leave the system on CPU — now the fallback
  is an explicit, logged decision, and ReID has its own loop-boot retry;
- QNN environment traps are handled in code: `ADSP_LIBRARY_PATH` must be exactly one
  directory (the staged qnnRoot) and is set by the detector itself; a duplicate entry
  causes `QNN_DEVICE_ERROR_INVALID_CONFIG`. Launch environments must therefore leave
  it unset. `DSP_LIBRARY_PATH` from fastrpc takes priority over `ADSP_LIBRARY_PATH` and is
  cleared inside `YoloDetector`.

### 5.6 Quantisation and model tooling

- models must be int8 QDQ to load on this QNN build; `tools/quantize_yolo.py`
  produces the QDQ ONNX and patches the known `Concat_5` quantisation defect;
- `tools/qnn_probe.py` validates placement (node counts per backend) before running
  the full app;
- measured on device: 945 HTP nodes / 4 CPU, initial load fp32/fp16 rejected,
  int8 QDQ accepted.

### 5.7 Offline validation, replay and A/B before default flips

The tracking/ReID work used a repeatable measurement loop:

1. **Instrumentation hooks** (compiled in, zero cost when unset): `ReIdRegistry`
   trace hook, ByteTrack `trackInfos()`, phase-8A dump hooks.
2. **Replay benches** (`gui/tests/reid_replay.cpp`, `repeat_bench.cpp`,
   `track_bench.cpp`, `tools/reid_gallery_bench.py`) run the same cyclic clips offline
   and report identity/claim metrics.
3. **Parity checks**: the S0 replay reproduces the default decisions exactly (0/1976
   mismatches on 8 clips) before any change is evaluated.
4. **A/B experiments** against fixed metrics (re-identification coverage, duplicate
   IDs, stranger IDs, switch counts, p99 latency) — the MIG MultiImage family was
   tested behind a flag and left experimental; V3 won the acceptance runs (12 loops:
   14 flat identities vs 43 for EMA, 0 new IDs after the loop, 0 duplicates in
   decisions) and became the default identity path;
5. **Feature flags / config switches** default to the validated choice; experimental
   paths (`lifecycleClaims`, `GalleryMode::MultiImage`, broadcast channel) stay OFF
   until accepted.

### 5.8 Accurate measurement discipline

- monotonic clock (`monoMsNow` / steady_clock) end-to-end; every frame carries its
  stamps;
- p50/p95 (and box-and-whisker charts) — never only averages;
- separate CPU preprocessing from NPU inference in the ReID meter (`prepMs` vs
  `inferMs`) — this is how the CPU resize was identified as 62 % of ReID cost and
  then optimised with NEON;
- the UI is never on the measurement path; no heartbeat lines in the console (only
  `--metrics-echo`); tests must not print periodic lines;
- decode benchmarks record traps (SW vs HW matrix, YouTube live, file seek) so the
  same pitfalls are not re-investigated.

### 5.9 NEON kernels with scalar references

Every hand-written AArch64 kernel has a scalar reference implementation and a test
that compares pixel geometry exactly (≤ 1 LSB per channel) and measures speed:

- `BayerConvert` (RAW10 → RGB32): 95 ms → 37–40 ms → the CSI 3280×2464 path is
  conversion-bound (9–10 fps), while 1080p runs 30 fps;
- `OsnetEncoder::prepareInputNeon`: 4.29 ms → 1.12 ms (3.8×), pair 6.90 → 3.72 ms;
- `YuvConvert` (NV12 → RGB32): HW decoders output NV12 only (Venus), so the NEON
  converter replaced `videoconvert` and removed the slow-motion bottleneck;
- `RgbToNv12` for the broadcast encoder (behind flag).

### 5.10 Upstream algorithms ported with provenance

ByteTrack is a faithful port with the upstream commit recorded in the header and its
license in the repo; OSNet comes from Qualcomm AI Hub (MIT) with the metadata
(quantisation scales, input layout) documented in the header; YOLOv8n detection/NMS
are implemented in-project with public model-free unit tests.

### 5.11 GUI as a research-grade desk, not a debug window

- own window system inside the main window (no OS child windows) → consistent
  compositing, snapping, layout persistence, custom cursor/affordance policy, and it
  works on Wayland/Xwayland/RDP where native child window moves are unreliable;
- painted views (source tree, column bands, trace, charts) instead of stock widgets
  where fine visual control and mouse semantics matter — hit-testing, wheel, pinned
  rows, drag dividers are explicit and unit-tested;
- CONFIG/WORKING duality separates *arranging the desk* from *watching the stream*;
  the config desk gates the video (stream paused) so editing never races decode;
- persistence everywhere a user makes a choice: desk layout JSON, active source
  type/key, model enable/backend, column widths (`source/colState`, models band),
  video Loop (`video/loop`), window state;
- explicit mouse/affordance rules in the base classes (frame affordances, collapse
  keeps header size and button positions, close chip 15 px, resize edges);
- every UI change is verified by an offscreen screenshot (internal grab, never X11
  x11grab — it is blind on rootless Xwayland) and the human-visible live RDP check.

### 5.12 Tests and verification on the target

- Qt-free core unit tests plus `evision_probe --mock` run without GUI;
- GUI tests use `QT_QPA_PLATFORM=offscreen`:
  `WorkspaceCore`, `DeskStore`, `FileSources`, `OnvifDiscovery`, `NetworkSource`,
  `TitleBarDrag`, `Percentile`, `FrameTrace`, `BusBridgeTeardown`, `BayerConvert`,
  `YuvConvert`, `GstYuvPlanes`, `SystemMetrics`, `SocialLiveWeb`, `BroadcastChannel`,
  `ReId`, `ReIdV3` — 16/16 passing on the QCS6490 target (17/17 with
  `EVISION_BUILD_BROADCAST=ON`);
- optional QNN reload/two-session probes exist as separate executables;
- all verification (build, ctest, offscreen screenshots, live RDP) is done on the
  target board; offscreen screenshots use the application's internal grab.

---

## 6. AI inference pipeline in detail

### 6.1 Current default chain (one frame)

| # | Stage | Where | Hardware | Typical cost | Notes |
|---|---|---|---|---|---|
| 1 | Capture | source thread | CSI/V4L2/GStreamer | 33 ms frame period @30 fps | CSI RAW10 1080p 30 fps; 3280×2464 is conversion-bound |
| 2 | Convert to BGRA32 | source / NEON kernel | CPU A78 | YUV NEON ~ms; Bayer NEON | HW decoder emits NV12 |
| 3 | Publish | FrameBus | CPU | < 1 ms | shared_ptr fan-out, per-sub queue |
| 4 | Content dedupe | YoloFrameConsumer | CPU | trivial | unchanged `contentSerial` → cached prediction |
| 5 | YOLOv8n detect | YoloFrameConsumer worker | QNN HTP (int8 QDQ) | p50 ≈ 21–30 ms; CPU ≈ 200 ms | 945 HTP nodes, 4 CPU; letterbox + NMS on CPU |
| 6 | ByteTrack | same worker | CPU A78 | sub-ms | Kalman XYAH + two-stage Hungarian |
| 7 | ReID stage | same worker | OSNet on HTP + NEON prep + gallery | prep ≈ 1.1 ms, HTP ≈ 2.6 ms per crop | gallery EMA/MultiImage/V3; Object ID assigned |
| 8 | Publish prediction | queued Qt signal | GUI thread | — | `predictionReady` → overlays, trace, tables |

The consumer is a *single worker stage*: YOLO, ByteTrack and OSNet run sequentially on
one subscription executor, sharing the single HTP device. This is deliberate: one
HTP inference at a time, deterministic ordering, no cross-thread model sharing.

### 6.2 YOLO / QNN

- runtime stack: ONNX Runtime 1.32 + QNN 2.52 (QNN EP plugin
  `libonnxruntime_providers_qnn.so`, backend `libQnnHtp.so`), staged under
  `third_party/onnxruntime` + `third_party/onnxruntime-qnn` (the build self-skips when
  absent);
- model: `models/yolov8n_int8_qdq.onnx` (not in repo), 640×640 input, 80 classes;
- backend selection: `--yolo-backend npu|cpu`, `--yolo-model`, `--yolo-qnn-root`
  (defaults to the staged QNN root);
- loading rules: only int8 QDQ loads on this QNN build; QNN EP registration sets
  `ADSP_LIBRARY_PATH` to exactly one directory; `DSP_LIBRARY_PATH` is cleared;
- graph placement is verified after load: 945 nodes on HTP, 4 on CPU;
- output decoding: YOLOv8 head `[rows][cols]` decode in source coordinates with
  letterbox inversion, class-aware NMS (`iou` 0.45, `confidence` 0.25).

### 6.3 ByteTrack

- parameters: `highThreshold` 0.5, `lowThreshold` 0.1, `matchThreshold` 0.8,
  `trackBuffer` 30 frames, `fps` 30, `fuseScore`, `reportTentative`, trail 32;
- states visible to the UI: Tentative → Tracked → Lost (buffer) → Removed (ID retired);
- the UI shows ByteTrack IDs in chips/labels (`#27`) next to the persistent ReID
  Object ID (`O:012`).

### 6.4 ReID and identity

- OSNet `w8a8` ONNX from Qualcomm AI Hub (MIT), 512-d L2-normalised embedding,
  model input `[1,3,256,128]` uint8 NCHW;
- gallery contract shared by all modes: match at cosine ≥ 0.65, uncertain band
  0.55–0.65, TTL 60 s (default V3 settings: 2 h TTL, 512 identities, match bands
  0.76/0.66), LRU cap, per-source partition;
- **V3 identity gallery** (default): view admission by evidence (novelty ≥ 0.85
  rejected as duplicate view; geometry Δaspect 0.25; luma Δ0.20; cooldown 2 s; ≤ 32
  views per ID); provisional identities (≥ 3 clean observations before minting; single-
  observation adoption gate 0.76, two-observation 0.70); per-frame uniqueness;
  co-visibility excludes merges; duplicate merge when mutual top-2 cosine ≥ 0.92;
  orphan absorption sweep every 5 s; 96 MB memory budget with eviction;
- **EMA** (still the default config path of the M5 implementation and its offline S0
  parity; selectable) and **MultiImage** (experimental, behind config);
- `--reid-mode` selects the mode; Settings exposes it; wrong combinations (e.g.
  reid off with leftover match=0.8) are reported as warnings to Log and terminal;
- **target by persistent Object ID**: click-to-target selects an object and follows
  its Object ID through track changes and loop boundaries, with a fallback to track ID
  before the ID is minted;
- the live `[REID]` meter line reports embeddings/s, prep vs HTP p50/p95, gallery size
  and verdict counts.

### 6.5 Multi-model ambition vs current reality

The architecture is a multi-model hierarchical pipeline by design (each detector /
tracker / encoder is a module behind the bus). **Currently implemented and validated:**
YOLOv8n detector → ByteTrack → OSNet ReID. YOLOv8 is used here as a *detector*, not a
general classifier; Pose/Face/Action rows in the Models panel exist but are disabled;
additional models would be added as new consumers/subscription stages without
changing the core. Note: the DSP/HTP wedge risk (a hung NPU requires a reboot) is a
platform constraint to respect when running several heavy models.

---

## 7. Hardware platform and performance notes

Target: Radxa Dragon Q6A (Qualcomm QCS6490): Kryo CPU (4× Cortex-A78 + 4× Cortex-A55),
Adreno GPU, Hexagon NPU (HTP V68), Venus video codecs (`/dev/video17` decoder,
`/dev/video18` encoder).

Measured on the device:

| Item | Result |
|---|---|
| YOLOv8n int8 QDQ on HTP | p50 ≈ 21–30 ms (945 HTP nodes / 4 CPU) |
| YOLOv8n on CPU reserve | ≈ 200 ms |
| OSNet w8a8 on HTP | ≈ 2.6 ms per crop |
| OSNet NEON preprocessing | ≈ 1.12 ms (scalar was ≈ 4.29 ms) |
| Bayer RAW10 → RGB32 NEON | 95 ms → 37–40 ms |
| CSI 1080p | 30 fps |
| CSI 3280×2464 RAW10 | 9–10 fps (conversion-bound on CPU) |
| ReID V3 on 12-loop MOT20 clip | 14 identities flat vs 43 EMA; 0 new IDs after loop |
| Broadcast H.265 RTP stage 1 | e2e 10.9 / 14.8 ms (behind flag, OFF) |

Known traps:

- `ADSP_LIBRARY_PATH` must contain exactly one entry (qnnRoot) or QNN device creation
  fails;
- `DSP_LIBRARY_PATH` (set by fastrpc) overrides `ADSP_LIBRARY_PATH` — cleared in
  `YoloDetector`;
- fp32/fp16 models do not load on this QNN build — int8 QDQ only;
- `Concat_5` breaks quantisation — fixed by `tools/quantize_yolo.py`;
- the second NPU session distorts single-session benchmarks — measure one at a time;
- a wedged DSP needs a board reboot (recovery probe: firmware/DT mismatch on this
  image);
- `x11grab` on `:0` is blind (rootless Xwayland) — screenshots use the app's internal
  grab;
- `GNU timeout` requires options before duration; SMMU fault → reboot;
- thermal: sustained 30 fps decode does not throttle; a long 4×A78 spin drops
  2.7 → 1.33 GHz at ~67 °C.

---

## 8. Building

### 8.1 Requirements

- Linux (Ubuntu 24.04) — ARM64 target, x86_64 works for the core;
- GCC with C++20 (or Clang), CMake ≥ 3.20; `make` (not ninja on the board);
- Qt 6 development packages ≥ 6.4.2: `Core Gui Widgets Network`, optionally
  `Multimedia`; `Qt6::Test` for tests;
- GStreamer via pkg-config (`gstreamer-1.0`, `gstreamer-video-1.0`,
  `gstreamer-app-1.0`) for HW/file/RTSP decoding on Linux;
- ONNX Runtime staged in `third_party/onnxruntime` (+ `onnxruntime-qnn` for QNN);
  the CMake build self-skips NPU features when the staged runtime is absent;
- model artifacts on device: `models/yolov8n_int8_qdq.onnx`, OSNet ONNX, QNN runtime
  root (e.g. `third_party/onnxruntime-qnn` or a QAIRT staging directory).

### 8.2 Configure, build, test

Qt-free core (root):

```sh
cmake -S . -B build -DEV_BUILD_TESTS=ON
cmake --build build -j4
ctest --test-dir build --output-on-failure
```

GUI subproject (Linux, the preset used on the board):

```sh
cd gui
cmake --preset linux-ubuntu24-release          # Unix Makefiles, RelWithDebInfo
cmake --build build/linux-ubuntu24-release -j4
QT_QPA_PLATFORM=offscreen ctest --test-dir build/linux-ubuntu24-release -j4
```

The binary lands in `gui/build/linux-ubuntu24-release/demo/evision_demo`.

GUI CMake options:

| Option | Default | Meaning |
|---|---|---|
| `EV_BUILD_TESTS` | ON | build GUI tests and benches |
| `EVISION_BUILD_SOCIAL` | ON | live web/HLS/YouTube-live source module |
| `EVISION_BUILD_BROADCAST` | OFF | desk H.265/RTP broadcast channel |

Root CMake options: `EV_BUILD_TESTS` (ON), `EV_WITH_GUI` (OFF — when ON, adds `gui/`
from the root).

Environment rule for launches: `unset ADSP_LIBRARY_PATH` — the detector sets it
itself.

---

## 9. Running the application

Example launch (from the build directory, with a staged model and a clip):

```sh
unset ADSP_LIBRARY_PATH
./gui/build/linux-ubuntu24-release/demo/evision_demo \
    --video-file <clip> --video-loop \
    --yolo-model models/yolov8n_int8_qdq.onnx --yolo-backend npu
```

Useful CLI options (see `--help` for the full list):

| Option | Purpose |
|---|---|
| `--video-file <path>` / `--image-file <path>` | open a video/image source at boot |
| `--video-loop` | loop the video (adds to the persisted `video/loop` state) |
| `--yolo-model <onnx>` / `--yolo-backend npu\|cpu` / `--yolo-qnn-root <dir>` | model and backend selection |
| `--reid-mode <mode>` | select the ReID gallery mode |
| `--source <type>` / `--ip-*` | source selection / network stream credentials |
| `--onvif-scan` | discover ONVIF cameras |
| `--csi-diag` | CSI hardware diagnostics |
| `--ws-live` / `--source-page <usb\|ip\|...>` | start unlocked desk / select source page |
| `--screenshot <png>` / `--snap-shot <png>` / `--source-shot <png>` / `--settings-shot <png>` / `--pct-shot <png>` | internal-grab screenshots (native density; usable offscreen) |
| `--metrics-echo` | print metrics to console |
| `--allow-multi-instance` | bypass the single-instance lock |

Desk basics:

- the main window is a frameless desk with a painted header; the leading menu button
  opens the window menu (checkmark = open, icon = type);
- **CONFIG** (unlocked) lets you move/resize/snap windows, drag column dividers in
  panels, and shows affordance cursors; the video decoder is parked in CONFIG
  ("STREAM PAUSED");
- **WORKING** (locked) freezes the desk and plays the video; click a YOLO box to
  select it as the target (follows the persistent Object ID);
- window type ids: `video` (Sub = online / file / image / social), `source`,
  `models`, `detections`, `reid` (ReID objects), `log`, `system`, `trace`,
  `pct` (percentile chart).

---

## 10. Tests and validation tools

Headless (Qt-free):

```sh
ctest --test-dir build --output-on-failure
./build/apps/probe/evision_probe --mock --frames 5
```

GUI tests (offscreen, on the board):

```sh
QT_QPA_PLATFORM=offscreen ctest --test-dir gui/build/linux-ubuntu24-release -j4
```

Suites: `WorkspaceCore`, `DeskStore`, `FileSources`, `OnvifDiscovery`,
`NetworkSource`, `TitleBarDrag`, `Percentile`, `FrameTrace`, `BusBridgeTeardown`,
`BayerConvert`, `YuvConvert`, `GstYuvPlanes`, `SystemMetrics`, `SocialLiveWeb`,
`BroadcastChannel`, `ReId`, `ReIdV3`.

Bench/validation executables (built under `gui/tests/`):

- `evision_repeat_bench` — repeated cyclic-video benchmark with optional dump
  (phase-8A replay, lifecycle claims, MIG/V3 experiments);
- `evision_track_bench` — ByteTrack bench;
- `evision_reid_replay` — offline ReID replay against default decisions (S0
  parity);
- `evision_probe_live`, `probe_decode`, `probe_encode` — decode/encode probes.

Python tools (`tools/`): `quantize_yolo.py` (int8 QDQ conversion + `Concat_5` fix),
`qnn_probe.py` (QNN placement report), `reid_gallery_bench.py` (gallery experiments).

Offscreen screenshot example (no display needed):

```sh
unset ADSP_LIBRARY_PATH
QT_QPA_PLATFORM=offscreen ./gui/build/linux-ubuntu24-release/demo/evision_demo \
    --ws-live --source-shot /tmp/source-band.png --source-page usb
```

---

## 11. Configuration and persistence

- **QSettings** (`EdgeVision` / `evision_demo`, file
  `~/.config/EdgeVision/evision_demo.conf`): active source (`source/activeType`,
  `source/activeKey`), video Loop (`video/loop`), Input Source State column width
  (`source/colState`), models band state (`[Model][Enabled][Backend]`), model backend
  selection (`models/backend`), ReID mode, settings window values;
- **Desk layout** — `DeskLayoutStore` writes window geometry/state as JSON; restore
  happens after `show()` against `normalGeometry` / main rect;
- **Single instance** — `QLockFile /run/user/1000/evision-demo.lock` with a
  `QMessageBox` on conflict; `--allow-multi-instance` bypasses (for tests/benches);
- CLI has priority over persisted state where it concerns the same switch (e.g.
  `--video-loop` can only enable Loop, never disable persisted state).

---

## 12. Extending the system

**Add a frame source**

1. Qt-free source: implement `evision::input::IInputSource`, register with
   `InputManager`; publish `core::Frame` to the bus.
2. GUI source: add a `QObject` class implementing `evision::FrameSource`
   (open/close/grab/frameReady) under `gui/framework/src/video/` and register its
   type in the source tree (SourceControlView) and the Sub=... page of video windows.
3. Respect the contract: source-pixel coordinates, `sequenceNumber` monotonic,
   `sourceEpoch` bump on open, `contentSerial` stable for identical stills, no heavy
   work on the GUI thread.

**Add an inference consumer stage**

1. Subscribe to `FrameBus` with `SubscriptionOptions` (queue depth, drop policy,
   `minInterval`);
2. Run CPU-heavy work on the subscription executor (never on the GUI thread);
3. Carry source stamps (`frameSequence`, `timestampMs`) in the result;
4. Deliver UI updates with `QMetaObject::invokeMethod(..., Qt::QueuedConnection)`.

**Add a model**

1. Stage the ONNX/QNN artifact outside the repo and add the load path to the CLI or
   Settings;
2. For QNN: verify placement with `tools/qnn_probe.py`, confirm int8 QDQ, keep the
   single-HTP-inference contract (one instance per worker, no concurrent `detect`);
3. Model-free unit tests for post-processing (decode/NMS are public statics in
   `YoloDetector` as the pattern to follow).

**Add a window type**

1. Create a subclass of `WorkspaceWindow` (or use the base + content widget);
2. Register a factory in `WindowRegistry` with a `typeId`;
3. Implement `paintEvent` + mouse policy in the base-class conventions (column band in
   CONFIG via `setDeskEditable`, cursor via `chromeCursorAt`, extras via
   `HeaderExtrasProvider`);
4. Add geometry persistence through `DeskLayoutStore` and a test in
   `gui/tests/test_workspace.cpp`.

**Add a metric / trace point**

1. Stamp with the monotonic clock inside the worker;
2. Extend `Frame` stamps or the trace payload; never block on the UI;
3. Surface in `FrameTraceMonitor`/`LatencyMonitor` and verify via `--metrics-echo`.

---

## 13. Known limitations and status

- **Target platform**: Linux only (ARM64 target, x86_64 dev); no Windows delivery
  builds.
- **Models are not in the repo** — they must be staged (YOLOv8n int8 QDQ, OSNet
  w8a8, QNN runtime libraries).
- **YOLOv8n is used as a detector**; the Models panel shows placeholder rows for
  Pose/Face/Action disabled. Multiple heavy models share one HTP and execute
  sequentially; a second concurrent NPU stream is not supported (and distorts
  measurements).
- **DSP wedge risk**: a hung NPU on this image needs a board reboot.
- **ReID**: V3 is the validated identity gallery; MultiImage is experimental
  (behind config); lifecycle claims are OFF by default; the multi-source
  identity partition is per `sourceId`.
- **GUI**: input desk has one `sourceView` pointer, so with two Input Source windows
  the lock change reaches only the last one; `EVISION_BUILD_BROADCAST` channel is
  stage 1 (flag OFF).
- **Packaging**: manual (build tree on device); no installer.

---

## 14. Third-party work and licenses

- **ByteTrack** — © 2021 Yifu Zhang, MIT (`LICENSE.BYTETrack`), ported to C++20 in
  `tracking/`.
- **OSNet** — person ReID model from Qualcomm AI Hub, MIT; ONNX artifact
  `osnet_x1_0` w8a8 (staged on device).
- **YOLOv8** — Ultralytics architecture; model artifact staged on device; decode/NMS
  implemented in-project.
- **stb_image** — vendored in `input/` (public domain / MIT), behind a decoder seam.
- **ONNX Runtime** (+ QNN EP) and **Qualcomm QNN runtime** — staged under
  `third_party/`, not committed.
- **Qt 6**, **GStreamer** — system dependencies.

> Staged artifacts under `third_party/` and `models/` carry their own licenses; the
> build self-skips features whose runtime is absent.
