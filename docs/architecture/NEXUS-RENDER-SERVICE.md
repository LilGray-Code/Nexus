# Nexus Render Service

## Purpose

The Nexus Render Service is a native kernel service for first-party Nexus applications. It uses the existing Nexus `int 0x80` application ABI and does not depend on a foreign operating-system syscall table, userspace runtime, window system, or graphics API.

Its first milestone gives an application a safe way to discover the available Virgl backend, allocate a bounded color target that it owns, clear that target, and receive the device completion fence.

## Native application calls

The Nexus SDK exposes these service calls:

| Nexus syscall | SDK operation | Purpose |
|---:|---|---|
| 16 | `nexus_app_render_query` | Return the active backend, capability bits, limits and fence counters |
| 17 | `nexus_app_render_resource_create` | Create a process-owned BGRA8 color target |
| 18 | `nexus_app_render_resource_destroy` | Destroy a resource owned by the calling process |
| 19 | `nexus_app_render_clear` | Clear an owned color target and return the completed fence |

The public structures are versioned and have fixed asserted sizes: 56 bytes for device information, 32 bytes for a resource description/handle, and 40 bytes for a clear request/result.

## Backend and truthful capability detection

The current adapter is VirtIO-GPU/Virgl. The service reports this backend only when:

1. The VirtIO-GPU driver is active.
2. VIRGL feature negotiation succeeded.
3. A Virgl context was created.
4. A supported capset was selected.
5. A fenced command submission completed and the driver marked the queue ready.

A fence proves protocol-level completion. It does **not** prove that the host used a physical GPU; a virtualized host can run a software renderer. Nexus therefore does not set its generic Intel/AMD/NVIDIA hardware-acceleration flags based on this service.

When no compatible Virgl context is ready, the query succeeds with backend `NONE` and a zero feature mask. Applications should keep using the native Nexus CPU/2D renderer.

## Resource safety

Each resource is attached to the PID of the currently executing Nexus process. A different process cannot clear or destroy a guessed resource ID. The service enforces:

- BGRA8_UNORM color-target resources only.
- Maximum width and height of 4096 pixels.
- Maximum 4,194,304 pixels per resource.
- Maximum 8 resources per process.
- Maximum 8,388,608 aggregate pixels per process.
- One resource can be operated on by only one service call at a time.
- A failed create rolls back its reserved service-table record.
- A failed destroy leaves the record visible for retry instead of forgetting a live GPU resource.
- Every resource is reclaimed before its owner process address space is destroyed. If reclamation fails, process exit is reported as failed and the record remains visible; the process reaper retries cleanup and refuses to release the PID/record until all resources are reclaimed.

The resource table is protected by a ticket lock with local interrupt masking, while GPU commands and fence waits occur outside the critical section. The host-test build replaces privileged interrupt operations with a single-threaded test shim.

## Current limits

This is a resource-and-clear service, not a general 3D drawing engine. It does not yet expose vertex/index buffers, triangle or mesh draw calls, shader programs, compute dispatch, texture sampling, depth/stencil attachments, blend/raster state, GPU readback, explicit swapchains, asynchronous queues, or device reset recovery at the application-service level.

For immediate native game development, the separate header-only `nexus/graphics2d.h` SDK provides a CPU-side XRGB8888 software rasterizer (clipped rectangles, integer lines, filled triangles and circles) and bounded framebuffer presentation in strips of at most 16,384 pixels. It remains independent from the Virgl service: games can use it when no Virgl context is available, without assuming 3D support.

It also does not provide OpenGL, Vulkan, Direct3D, or another operating system's graphics API. These are not the implementation foundation for Nexus. New graphics functionality will be designed as native Nexus interfaces and added only when the kernel driver, user-facing contract, ownership model, and tests are ready.

## Verification

CI runs the host render-service tests for capability gating, resource format/dimension limits, per-process budgets, cross-process access denial, fenced clear reporting, and cleanup/retry behavior. It also compiles the SDK ABI layout assertions, links the complete custom kernel, checks the native service symbols, and validates the release source manifest.

These tests validate the service contract and integration; they do not certify physical GPUs or an accelerated desktop.
