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
- optional AC'97 48 kHz, signed 16-bit stereo output through a bounded per-process queue. A process can submit single-source blocks or mix up to eight app-provided S16 stereo sources per block, apply independent left/right unsigned Q15 gains, sum in a wider integer type, saturate to S16, and queue up to 1,024 frames per syscall. Each process has an independent 4,096-frame kernel ring with partial-write/backpressure reporting; the kernel audio service mixes up to eight process streams into each hardware DMA block. The calling app can set its own left/right output gain and pause/resume its own stream. The process's final queued audio is drained after exit.

The kernel checks user pointers before copying data. Frame submission is capped at 16,384 source pixels per call. Input events and all SDK structures have fixed layout assertions in `kernel/tests/app_abi_layout_test.c`.

## Build the example

Install an x86-64 bare-metal GCC cross compiler, then run:

```sh
make -C sdk
make -C sdk inspect
```

This produces `sdk/build/kinetic_demo.elf`, `sdk/build/gamepad_demo.elf`, `sdk/build/audio_demo.elf`, `sdk/build/audio_mix_demo.elf`, and `sdk/build/pie_demo.elf`. The first three are static ET_EXEC images. The PIE demo is a static ET_DYN image that verifies the kernel's relative-relocation handling; none of these demos requires external shared libraries or a dynamic interpreter. Put a demo on a readable Nexus volume and use the desktop Files app's Run action to launch it. Press Escape to exit each demo. The gamepad demo displays normalized axis bars and button state, and clears its connected state when xHCI reports a controller disconnect. The audio demo queues 440 Hz stereo test-tone chunks into its process-owned stream. The audio-mix demo supplies 440 Hz and 660 Hz sources with independent left/right gains; both demos retry only the unaccepted tail when the per-process queue reports backpressure.


The `inspect` target also reports ELF headers/program headers and a short disassembly using `file`, `readelf`, and `objdump`. It is a host-side build/inspection workflow; these tools are not yet shipped as native Nexus applications.

Override the toolchain prefix when needed:

```sh
make -C sdk CROSS_COMPILE=x86_64-linux-gnu-
```

The example uses a 128×96 software-rendered frame, submits it through the native display syscall, reads live keyboard/mouse events, and sleeps one 100-Hz timer tick between frames. On the existing VirtIO-GPU path, frame updates are transferred and flushed through the VirtIO 2D display queue. Other displays use the active firmware framebuffer.

## Compatibility boundary

This is a first-party native ABI, not POSIX, Win32, SDL, Vulkan, OpenGL, or Direct3D. Native app code can use x87/SSE2 floating-point and vector math, but must not use AVX/AVX2/FMA. The current process runner is a foreground, synchronous launcher; it does not yet provide general-purpose user-process multitasking, a shared-library dynamic linker, a window manager API, audio capture, a real-time audio server, or a 3D rendering API. The kernel queues and mixes up to eight independent process streams across DMA periods, but the current process runner is a synchronous foreground launcher; concurrent application audio is therefore not yet exercised by concurrently scheduled user processes. AC'97 remains a single-buffer 48 kHz stereo output path; Intel HD Audio, capture, resampling, synchronized multi-device clocks, and USB/Bluetooth audio remain future work. Generic USB HID gamepads are decoded through xHCI using a bounded parser for up to eight independent input Report IDs; BLE HOGP gamepads use GATT Report Reference handles and the same multi-report snapshot decoder after the encrypted-link gate. Standard HID axes, buttons and hat/D-pad fields are supported, and controller disconnect events reach the app queue. Composite sibling gamepad interfaces, proprietary XInput, Classic Bluetooth gamepad HIDP, rumble/force feedback, vendor-specific HID extensions, arbitrary report usages and physical controller compatibility remain unsupported or unverified. VirtIO-GPU support here is **2D scanout and presentation only**; it must not be described as hardware-accelerated 3D rendering.

Windows PE applications and commercial Windows games do not run through this ABI. Native packages, publisher signatures, runtime libraries, and compatible device drivers remain required ecosystem work. Applications should query the ABI version and display capabilities instead of assuming a particular machine.
