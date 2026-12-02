# Nexus Gaming and Desktop Expansion

Status: native game-library and performance foundations are implemented; a first bounded native render-service API is now wired into the Nexus kernel and SDK. This is a description of Nexus-owned interfaces, not a plan to implement another operating system's ABI or runtime.

## Native game library

The desktop Terminal accepts:

- `games` — list registered game profiles and their current compatibility status.
- `game NEXUS_BREAKOUT` — run the bundled first-party Breakout game through the Nexus process loader.

The library is stored as checksummed `GAMES.NXL` metadata on writable NXFS, supports up to 24 entries, rejects corrupted files, and is not silently overwritten with defaults. The first launch backend is limited to root-level static Nexus ELF files supported by the current foreground process runner.

## Native compatibility and capability reporting

The game assessor reports whether a profile's stated requirements are present, missing, untested, or require retesting after hardware/driver changes. It does not infer support from PCI names, website links, or Store labels. It reports the bounded Nexus static-ELF path, standard HID gamepad input, 2D display, and AC'97 playback when available. The restricted Virgl render service is separately exposed as a native app capability; it is not advertised as a general-purpose 3D graphics API or proof of physical-GPU execution.

The current process model runs one foreground user application synchronously. It does not yet provide independent concurrent user processes, a complete window compositor, a dynamic application library loader, or system-wide resource accounting.

## Native Render Service

The first app-facing graphics resource interface is described in [Nexus Render Service](NEXUS-RENDER-SERVICE.md). The service uses Nexus ABI calls 16–19 and the kernel's own process identity:

- Query the current render backend and its verified feature bits.
- Create an app-owned BGRA8 color target within strict per-process and per-resource bounds.
- Clear the target using a fenced Virgl command sequence and receive the completed fence value.
- Destroy a target explicitly or have the kernel reclaim it when its owner process exits.

The only current adapter is VirtIO-GPU/Virgl, and it is advertised only after the driver has negotiated a supported capset, created a context, and completed its fenced submission check. A software-rendered virtual host can satisfy that protocol, so fence completion does not certify physical GPU acceleration.

The API intentionally does not expose raw Virgl command streams to applications. It does not yet support general triangle/mesh drawing, shaders, compute dispatch, textures/samplers, depth/stencil, blend pipelines, GPU readback, or an accelerated Nexus desktop. The desktop remains CPU-rasterized with its existing 2D presentation path.

## Frame pacing and performance metrics

The kernel includes a monotonic frame-deadline pacer and bounded metric aggregation for frame time/FPS, percentiles, dropped frames, CPU/GPU usage, input-to-present latency, loading duration, and memory usage. Measurement validity is explicit, so missing data is not presented as zero. The current foreground process and compositor do not yet feed all of these live samples into the report.

## Current state

| Area | Current state |
|---|---|
| Native game catalog | Persistent checksummed `GAMES.NXL` library |
| Bundled game | Nexus Breakout static ELF |
| Controller input | Standard USB HID and BLE HOGP snapshots through the native SDK |
| 2D graphics | CPU rasterizer and VirtIO 2D scanout |
| Native 3D resource API | Bounded VirtIO/Virgl color targets, clear and completion fences |
| General 3D rendering | Not implemented |
| General shaders/compute | Not implemented |
| Native performance math | Host-tested; live data integration is incomplete |
| Physical GPU certification | Not performed; VirtIO/Virgl may use host software rendering |
| Audio | AC'97 PCM playback on supported hardware; no general mixer yet |
| Process model | One synchronous foreground user application |

## Native-only next milestones

1. **Expand the Nexus graphics contract:** add validated triangle/vertex-buffer operations, texture resources, pipeline state, and resource transfer only after the corresponding driver commands and cleanup tests exist.
2. **Improve display integration:** connect app-owned render surfaces to a safe presentation/swap operation and damage tracking, while preserving the CPU raster fallback and verified recovery path.
3. **Add a native audio engine:** multi-stream queues, mixing, resampling, latency controls, device discovery and recovery across supported audio hardware.
4. **Complete the Nexus app process model:** safe independent processes, preemptive app scheduling, resource quotas, window lifetime, application startup/shutdown and crash recovery.
5. **Improve game input:** stable controller profiles, hot-plug, deadzones, mapping, and haptics where the device protocol supports them.
6. **Build the native app ecosystem:** signed Nexus packages, dependency metadata, install/update/rollback, permissions, and verified downloadable content.
7. **Validate per device:** QEMU/virtual-device tests followed by physical Intel/AMD CPUs, GPU adapters, NVMe/SATA storage, wired/wireless controllers, audio devices, and suspend/resume tests. Anti-cheat or protected-content mechanisms must never be bypassed or spoofed.

Nexus may borrow useful interaction ideas from existing operating systems, but its kernel, native interfaces, application runtime, package format, and drivers remain Nexus implementations.
