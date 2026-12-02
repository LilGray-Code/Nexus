# Nexus Gaming and Desktop Expansion

Status: implementation foundation added to the original-kernel development line. This document distinguishes code that is present from work that is still required for broad PC-game and Windows-application compatibility.

## What this update adds

### Native game library

The desktop Terminal now accepts:

- `games` — list registered game profiles and their current compatibility status.
- `game NEXUS_BREAKOUT` — run the bundled first-party Breakout game through the existing Nexus native-process loader.

The default profile is registered only when a game-library file does not already exist. The library is stored as `GAMES.NXL` on writable NXFS and supports up to 24 entries. Each record stores a stable ID, title, native executable leaf name, game version, compatibility declaration, tested build ID, test note, GPU/driver identity, launch count, and last-played ticks.

The file has a versioned header and SHA-256 payload checksum. Invalid or corrupt files are rejected and are not automatically overwritten with defaults. When NXFS is not writable, the bundled profile can still be used for the current boot, but changes cannot be persisted.

The first launch backend is intentionally restricted to root-level static Nexus ELF files supported by the existing process runner. A requested game ID never routes an arbitrary file to the native loader.

### Capability-based compatibility assessment

A game profile states its platform, graphics API, anti-cheat requirements, and additional required capabilities. The assessor reports one of the explicit states:

- ready to test;
- verified on this exact configuration;
- playable with recorded limitations;
- missing a required runtime or driver;
- anti-cheat unavailable or unknown;
- retest required after a GPU/driver change;
- tested and unsupported.

A verified result is bound to the tested game capabilities and GPU/driver IDs. A hardware change invalidates the old result and requires a retest.

System capability discovery reports only known Nexus interfaces: the bounded native static-ELF process path, standard HID gamepad input, an active 2D display, AC'97 playback when the codec is ready, SSE3 when exposed by CPUID, and GPU acceleration only when a graphics driver has explicitly marked the runtime acceleration flag active. PCI identification alone never enables a GPU API.

The assessment deliberately leaves Linux syscall/POSIX ABI, glibc, dynamic linking, Steam, Wine, Proton, Win32, OpenGL, Vulkan, DXVK, VKD3D, GPU fence synchronization, and anti-cheat integration unavailable until their complete runtimes exist. This prevents Store entries or detected GPUs from being mislabeled as working game support.

### Reusable Virgl buffer and triangle path

The bounded 3D driver interface now includes a guest-to-host upload operation
for tracked PIPE_BUFFER vertex resources and a typed triangle draw operation.
Callers supply a 36-byte, three-vertex float3 buffer, a validated 2D
B8G8R8A8 render target, and four IEEE-754 binary32 RGBA channel bit patterns.
The driver uploads and fences the vertex data, binds the shader/pipeline state,
sets a fragment constant buffer for the chosen color, and submits the draw with
a completion fence. After each draw, the encoder unbinds the framebuffer,
vertex buffers, shader stages, and pipeline state, then destroys the temporary
surface, shader, vertex-element, blend, rasterizer, and depth/stencil objects.
The same bounded handle set can therefore be reused for repeated draws in one
context without accumulating stale host objects. The render target can then be
read back separately for pixel verification.

A bounded TGSI-text variant also accepts caller-supplied vertex and fragment
shader text (up to 4 KiB per shader), while retaining the same fixed float3
vertex-element and fragment-constant layout. This is a low-level Virgl/Gallium
shader-text interface, not a GLSL compiler or an OpenGL/Vulkan userspace API.

The indexed path accepts 16-bit and 32-bit triangle-list indices. Index
contents are checked when uploaded, the maximum index is checked against the
tracked vertex-buffer length before drawing, and the index-buffer binding is
cleared after the draw. The layout-aware path accepts up to eight interleaved
attributes in one vertex buffer, with 32-bit float R, RG, RGB and RGBA formats,
per-attribute byte offsets, and a caller-selected stride. Both non-indexed and
indexed TGSI draw APIs are exposed; the indexed variant accepts the validated
16-bit or 32-bit index buffers and checks the maximum vertex index against the
submitted vertex count. It rejects other vertex-buffer slots and instancing
until those features are implemented. TGSI vertex and fragment programs are
supplied by the caller and are passed to the host Virgl compiler; Nexus does
not yet compile GLSL or HLSL. The bring-up self-test performs repeated
non-indexed and indexed draws with both index widths using the position-plus-
color layout, and reuses temporary pipeline handles only after their previous
objects have been unbound and destroyed.

This is a first reusable primitive, not a full rendering engine: it still lacks
arbitrary multi-buffer/instanced layouts, texture resource and sampler
pipelines, depth testing, configurable blending modes, pipeline caching,
general shader-language compilation, and a userspace graphics API. The desktop
continues to render through its CPU rasterizer.

### Virgl render-target readback verification

The Virgl bring-up path now goes beyond a no-op fence check. After creating a
Virgl context, it allocates a small B8G8R8A8 render target, issues a red clear,
attaches a bounded guest DMA backing, requests TRANSFER_FROM_HOST_3D, converts
the returned BGRA bytes into RGBA, and compares every pixel against the expected
opaque-red value. The transfer is limited to 4 MiB. DMA pages are not freed
until RESOURCE_DETACH_BACKING is acknowledged; if a queue timeout leaves
ownership ambiguous, the pages remain tracked for cleanup rather than risking
a DMA use-after-free.

The bring-up diagnostic checks a clear, repeated non-indexed triangles,
and indexed triangles using both 16-bit and 32-bit index buffers. A guest-backed
float3 vertex buffer and the index buffers are uploaded with fenced transfers;
TGSI vertex/fragment shaders, rasterizer/blend/depth-stencil state, and a
viewport are configured before DRAW_VBO. Fenced host-to-guest transfers then
check interior pixels and the untouched green exterior after each draw. This
small test exercises a fixed vertex layout and fragment color constant; it is
not a general shader compiler or general-purpose 3D engine.

A successful result proves that the host renderer returned pixels matching
this triangle workload. It does **not** identify whether the host used a
physical GPU or a software renderer, does not certify any Intel/AMD/NVIDIA
device, and does not enable the general 2D/3D acceleration flags. The desktop
continues to render through the CPU framebuffer path.

### Fixed-point stereo mixer foundation

A bounded software mixer is now included in the custom kernel. It combines up
to eight 48 kHz interleaved S16 stereo blocks, applies independent left/right
Q15 gains, zero-pads shorter blocks, rounds scaled values, and saturates the
sum to signed 16-bit output. The implementation performs no floating-point
operations or dynamic allocations and is host-tested for clipping, gain,
mixing, bounds, and empty-input silence.

The mixer is linked into the kernel and is exposed through an AC'97 mixed-submit
entry point. A kernel audio service now maintains up to eight independent
owner-tagged streams, each with a 4096-frame ring buffer, left/right gain,
pause/resume, nonblocking writes, and status queries. Its main-loop pump builds
a 1024-frame mix and advances source queues only after AC'97 accepts that DMA
block; a busy device leaves queued frames intact. The queue API and ring-wrap,
partial-write, pause, gain, and backpressure behavior have host regression tests.

The hardware transport is still AC'97-only and submits one DMA block at a time.
The stream manager is a kernel-side interface, not yet a user-mode audio syscall
or a full audio server. Resampling, capture, device hot-switching, USB Audio
Class, Bluetooth audio codecs/transports, and low-latency synchronization across
multiple output devices remain unimplemented.

### Frame pacing and performance-report core

The kernel now includes a monotonic frame-deadline pacer and a bounded performance aggregation module. Given actual samples from a future compositor/process instrumentation path, it can calculate average frame time/FPS, frame-time p50/p95/p99 buckets, missed frame deadlines, CPU/GPU busy-time ratios, input-to-present latency percentiles, loading duration, and resident/GPU-memory peaks.

Every measurement source has an explicit validity flag. Missing GPU, CPU, input, or memory samples remain unavailable rather than being reported as a fabricated zero. Deadline arithmetic rejects overflow, and the pacer advances absolute deadlines without busy-waiting.

This is a tested reporting foundation, not yet a live Game Bar or Task Manager overlay: the current game process path is synchronous and the compositor/driver does not yet feed live per-game GPU, CPU, memory, or present timestamps into the module.

## Present capabilities and limits

| Area | Current state |
|---|---|
| Bundled native Nexus game | Breakout ELF is included in the system pack and can be launched with `game NEXUS_BREAKOUT` |
| Standard controller input | USB HID and BLE HOGP gamepad snapshots are exposed through the Nexus app ABI |
| 2D graphics | CPU-side raster/framebuffer and current VirtIO 2D scanout path |
| Virgl 3D primitive | Vertex-buffer upload, validated 16/32-bit index buffers, and bounded non-indexed/indexed TGSI triangle-list draws with up to eight interleaved float attributes; not a general rendering engine |
| Virgl draw test | 16×16 clear plus repeated non-indexed/indexed triangles and position-plus-color TGSI mesh readback; no physical-GPU execution proof |
| Audio | AC'97 PCM output, eight owner-tagged kernel stream queues, per-stream gain/pause and bounded software mixing; no user-mode audio server or USB/Bluetooth audio yet |
| Game profiles | Persistent, checksummed NXFS library with explicit compatibility states |
| Frame performance math | Implemented and host-tested; not connected to live per-game samples yet |
| OpenGL / Vulkan | Not implemented as general userspace graphics APIs |
| Hardware 3D acceleration | Not generally implemented or certified |
| Steam / Linux games | No Linux syscall ABI, POSIX environment, glibc runtime, Steam client, or dynamic ELF stack |
| Windows games | No PE loader, Win32 API, DirectX runtime, Wine/Proton, or DXVK/VKD3D |
| Anti-cheat | No provider integration; unknown/kernel anti-cheat profiles fail closed |
| Physical gaming certification | Not performed; QEMU/host tests do not certify arbitrary PC hardware |

## Roadmap toward broader Windows-like desktop and gaming support

1. **Process/runtime base:** preemptive process scheduling, multiple independently protected processes, robust thread lifecycle, dynamic ELF linking, shared libraries, signals, and stable process resource accounting.
2. **Graphics base:** driver-owned GPU memory and command queues, fences/synchronization, safe reset/recovery, then a Vulkan implementation and a compatible OpenGL path/translation layer with conformance tests. Hardware support must be per-device and per-driver.
3. **Gaming APIs:** SDL-like input/window/audio interfaces, XInput-compatible controller mapping, hot-plug, rumble/haptics where the device supports it, low-latency audio mixing, fullscreen/presentation timing, frame pacing, screenshots, and overlay telemetry.
4. **Linux application compatibility:** stable Linux syscall ABI, POSIX semantics, 32/64-bit dynamic ELF loader, glibc runtime, thread/TLS support, filesystems, sockets, audio server, D-Bus session, and a supported window-system interface.
5. **Windows application compatibility:** PE/COFF loading, Win32 API surface, registry/configuration model, graphics/audio/input mappings, and a separately tested compatibility layer. PE file recognition alone is not Windows compatibility.
6. **Game translation/runtime:** Wine/Proton integration, DXVK/VKD3D only after Vulkan and synchronization are reliable, Steam runtime and client support, controlled runtime updates, and per-game regression testing.
7. **Validation:** QEMU smoke tests followed by real Intel/AMD CPU, Intel/AMD/NVIDIA GPU, NVMe/SATA, keyboard/mouse, wired/wireless controller, audio, display, suspend/resume, and network matrices. Anti-cheat must use an authorized provider path; never bypass or spoof it.

The update keeps the custom Nexus kernel and desktop as the platform foundation. It does not replace them with a prebuilt Linux distribution, and it does not claim Windows parity until the corresponding APIs and applications pass real compatibility tests.
