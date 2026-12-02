# Nexus Native Application SDK (preview)

## What this SDK targets

The first Nexus-owned native application ABI targets x86-64 **static ELF64 ET_EXEC and constrained static PIE (ET_DYN)** programs. Static PIE is relocated by the kernel using symbol-free `R_X86_64_RELATIVE` entries only; it has no external shared-library dependencies, interpreter, TLS, or general dynamic linker. Applications are entered in ring 3 and use the Nexus `int 0x80` ABI from `kernel/include/nexus/app.h`. Nexus explicitly enables x87 and SSE2 for a foreground app, saves/restores the kernel's 512-byte FXSAVE state across that app, and clears XMM registers before entry. Kernel code is compiled to avoid FPU/SIMD use while an app is running. AVX/AVX2/FMA remain disabled because the OS does not yet manage full XSAVE extended state. The ABI currently exposes:

- stable ABI version query and process exit;
- standard-output writes and bounded root-file open/read/write/close calls;
- keyboard and mouse event polling through the original stable 12-byte input event;
- separate gamepad polling for standard xHCI USB HID and encrypted BLE HOGP controllers, with multi-report snapshot merging, a 32-bit button mask, up to eight normalized axes, an eight-way hat, and disconnect events (the controller pool is bounded to 32 USB gamepad slots and four Bluetooth links);
- display size, pixel format, and byte stride;
- monotonic timer ticks and interruptible sleep;
- bounded XRGB8888 framebuffer blits;
- optional AC'97 48 kHz, signed 16-bit stereo PCM playback in one bounded DMA chunk (maximum 1,024 frames per submission);
- optional Virgl resource-service calls for a process-owned BGRA8 color target and fenced clear, when a verified VirtIO-GPU context is ready.

The kernel checks user pointers before copying data. Frame submission is capped at 16,384 source pixels per call. Input events and all SDK structures have fixed layout assertions in `kernel/tests/app_abi_layout_test.c`.

## Build the example

Install an x86-64 bare-metal GCC cross compiler, then run:

```sh
make -C sdk
make -C sdk inspect
```

This produces `sdk/build/kinetic_demo.elf`, `sdk/build/gamepad_demo.elf`, `sdk/build/audio_demo.elf`, `sdk/build/pie_demo.elf`, `sdk/build/breakout_game.elf`, `sdk/build/render_service_demo.elf`, and `sdk/build/graphics2d_demo.elf`. They are freestanding static Nexus application images except the PIE demo, which is a static ET_DYN image that verifies the kernel's constrained relative-relocation handling; none requires external shared libraries or a dynamic interpreter. Put a demo on a readable Nexus volume and use the desktop Files app's Run action to launch it. Press Escape to exit the interactive demos. The gamepad demo displays normalized axis bars and button state, and clears its connected state when xHCI reports a controller disconnect. The audio demo requests one 1,024-frame AC'97 PCM chunk at a time and plays a 440 Hz stereo test tone when a supported controller is present. The graphics demo uses the Nexus software rasterizer to draw clipped rectangles, lines, filled triangles, and circles, then presents its XRGB8888 surface through the native framebuffer-blit ABI.
The bundled Breakout game also uses the same graphics helper for its HUD, bricks, paddle, ball, and game-over overlay, so the helper is exercised by a real interactive game sample.


The `inspect` target also reports ELF headers/program headers and a short disassembly using `file`, `readelf`, and `objdump`. It is a host-side build/inspection workflow; these tools are not yet shipped as native Nexus applications.

Override the toolchain prefix when needed:

```sh
make -C sdk CROSS_COMPILE=x86_64-elf-
```

The example uses a 128×96 software-rendered frame, submits it through the native display syscall, reads live keyboard/mouse events, and sleeps one 100-Hz timer tick between frames. On the existing VirtIO-GPU path, frame updates are transferred and flushed through the VirtIO 2D display queue. Other displays use the active firmware framebuffer.

## Native software graphics helpers

Applications may include `nexus/graphics2d.h` for a small CPU-side rasterizer over an application-owned XRGB8888 buffer. It provides bounded surface initialization, clip rectangles, clear, clipped rectangle fill, clipped integer lines, filled triangles with either vertex winding, and filled circles. The helper caps surfaces at 4096×4096 and validates row stride/storage bounds. Drawing is ordinary Nexus SDK code; no external window system or foreign graphics API is required.

Use `nexus_gfx2d_present()` to submit the surface through the existing Nexus framebuffer-blit syscall. Presentation is split into vertical strips of at most 16,384 pixels per request, preserving the source stride. The desktop's existing 2D display path remains the safe fallback. This is CPU rasterization, not a 3D API, a shader pipeline, or proof of GPU acceleration.

The separate native Render Service exposes only Virgl capability query, process-owned BGRA8 color-target allocation/destruction, and fenced color clears. Its fence means the command completed in the virtual graphics protocol; the host may still use software rendering. The service does not yet draw triangles, compile shaders, sample textures, or present a 3D surface to the desktop. See [Nexus Render Service](../architecture/NEXUS-RENDER-SERVICE.md).

## Compatibility boundary

This is a first-party native ABI, not POSIX, Win32, SDL, Vulkan, OpenGL, or Direct3D. Native app code can use x87/SSE2 floating-point and vector math, but must not use AVX/AVX2/FMA. The current process runner is a foreground, synchronous launcher; it does not yet provide general-purpose user-process multitasking, a shared-library dynamic linker, a window manager API, audio capture, or multi-stream mixing. The software 2D helpers are CPU-side. The separate Virgl render service is limited to owned color-target creation and fenced clears, not general 3D drawing. AC'97 playback is currently a single-buffer 48 kHz stereo path; Intel HD Audio, capture, low-latency streaming, and multi-application mixing remain future work. Generic USB HID gamepads are decoded through xHCI using a bounded parser for up to eight independent input Report IDs; BLE HOGP gamepads use GATT Report Reference handles and the same multi-report snapshot decoder after the encrypted-link gate. Standard HID axes, buttons and hat/D-pad fields are supported, and controller disconnect events reach the app queue. Composite sibling gamepad interfaces, proprietary XInput, Classic Bluetooth gamepad HIDP, rumble/force feedback, vendor-specific HID extensions, arbitrary report usages and physical controller compatibility remain unsupported or unverified. The desktop's VirtIO-GPU presentation path remains 2D scanout. A separate native Virgl resource service can query a ready context, create/destroy an app-owned BGRA8 color target, and submit a fenced color clear; it is not a general drawing API and does not prove that a virtual host uses physical GPU acceleration.

Windows PE applications and commercial Windows games do not run through this ABI. Native packages, publisher signatures, runtime libraries, and compatible device drivers remain required ecosystem work. Applications should query the ABI version and display capabilities instead of assuming a particular machine.
