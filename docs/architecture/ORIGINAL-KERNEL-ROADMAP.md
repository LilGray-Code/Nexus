# Nexus OS: Original Kernel Architecture and Migration Roadmap

**Status:** K0–K2 boot, memory, exceptions, PIC/PIT timer, cooperative scheduler, ACPI and read-only I/O APIC probe passed BIOS/UEFI QEMU CI; K3 PCI discovery being added; direct I/O APIC timer routing remains disabled  
**Target:** Broad x86-64 PC compatibility across vendors and generations, with UEFI and legacy BIOS boot in the first public release  
**Physical test strategy:** A rotating multi-vendor hardware matrix; no single laptop model defines compatibility  
**Long-term requirement:** Nexus-owned kernel and userland; no FreeBSD or Linux kernel at runtime.

## 1. Product decision

Nexus is to become an independent operating system, not a FreeBSD distribution and not a Linux distribution.

The first milestone is a small, auditable Nexus kernel that boots, reports hardware, manages memory, and can launch a minimal Nexus user process. The existing Debian-based ISO is retained as a historical prototype and is not the base for the new system.

FreeBSD may be used as a *temporary development/reference environment* for toolchains, emulation, and hardware research. No FreeBSD kernel, FreeBSD userland, or Linux kernel is part of the final Nexus runtime. This distinction must remain explicit in release notes and dependency audits.

## 2. Initial technical choices

| Area | Initial decision |
|---|---|
| CPU / ABI | x86-64 only for the first kernel generation |
| Kernel implementation | C for core and drivers, x86-64 assembly for entry/interrupt/context-switch code; evaluate Rust for isolated new subsystems after the ABI stabilizes |
| Bootloader | Limine, pinned to a reviewed release and commit |
| Boot protocol | Limine protocol; kernel is a freestanding ELF64 image |
| Firmware modes | UEFI x86-64 and legacy BIOS on x86-64 CPUs |
| Disk layout | GPT for UEFI; BIOS boot partition for BIOS-on-GPT, with an MBR/hybrid ISO path for removable media |
| Kernel format | ELF64, with explicit linker script and symbols |
| Early console | Serial COM1 plus framebuffer/text fallback |
| Build | Reproducible cross-build using a pinned x86_64-elf toolchain |
| Test | QEMU/OVMF for UEFI, QEMU SeaBIOS for legacy BIOS, then physical hardware |
| Root filesystem | Start with a read-only initramfs / ramdisk; add a documented on-disk format and installer only after block I/O is reliable |
| Userland | Nexus-owned minimal userland and syscall ABI; do not assume FreeBSD or Linux binaries will run |
| Desktop | Nexus compositor/shell after graphics, input, process, and IPC foundations exist |
| Browser | Preserve the existing browser UX and AI HTML, but port the application only after a supported userland, window system, networking, TLS, and browser-engine strategy exist |

### Bootloader rationale

Limine is a third-party bootloader, not the Nexus kernel. Its published documentation describes x86-64 support and both UEFI and BIOS installation paths, including hybrid ISO creation. Pin the exact version and verify its license, source, and checksums in the build. Do not copy an unreviewed binary into a release.

The kernel must not depend on firmware services after its boot handoff. It should validate the bootloader-provided memory map and framebuffer information before using them.

## 3. Repository structure to introduce

Keep the existing Debian prototype and build workflow untouched on `main`. Develop the new OS on a separate branch and introduce these directories incrementally:

```text
docs/
  architecture/
    ORIGINAL-KERNEL-ROADMAP.md
    KERNEL-ABI.md
    BOOT-PROTOCOL.md
    DRIVER-MATRIX.md
  hardware/
    latitude-5410.md
kernel/
  arch/x86_64/
    boot/
    cpu/
    interrupts/
    paging/
  core/
    memory/
    scheduler/
    ipc/
    syscall/
  drivers/
    acpi/
    pci/
    serial/
    framebuffer/
    storage/
  include/
  linker/
boot/
  limine/
  iso/
userland/
  init/
  libc/
  shell/
  services/
desktop/
  compositor/
  shell/
apps/
  nexus-browser/
  nexus-ai/
installer/
tests/
  qemu/
  boot/
  kernel/
toolchain/
  versions.lock
  scripts/
.github/workflows/
  nexus-kernel-ci.yml
```

Do not move or delete the current archive, installer, or workflow during the initial kernel work. The new workflow must have a distinct artifact name, for example `NexusOS-OriginalKernel-UEFI-BIOS`, so users cannot confuse it with the old Debian image.

## 4. Kernel milestones and acceptance criteria

### K0 — Build and boot contract

- Pin compiler, assembler, linker, Limine release, QEMU, and image tools.
- Add a linker script and kernel ELF target.
- Define the boot information structure and version checks.
- Build a hybrid ISO that contains UEFI and BIOS boot paths.
- CI boots the image under both OVMF and SeaBIOS.

**Exit:** CI proves the same kernel image reaches its entry point in both firmware modes and prints a versioned boot banner to serial.

### K1 — CPU and early kernel

- Establish a known-good stack and calling convention.
- Install GDT, IDT, exception handlers, and a double-fault path.
- Configure x86-64 page tables and enforce W^X where practical.
- Parse and validate the memory map.
- Add a physical page allocator and kernel heap.
- Add panic, assertion, and serial logging facilities.

**Exit:** Kernel reports CPU features and memory map, handles expected exceptions, and passes allocator tests without firmware calls.

### K2 — Interrupts, time, and multiprocessor support

- Initialize APIC/IOAPIC where available.
- Add PIT/HPET or another validated timer source.
- Add a monotonic clock.
- Bring up additional CPU cores using a staged SMP implementation.
- Add preemptive scheduling only after interrupt and context-switch tests pass.

**Exit:** Timer interrupts and scheduler tests pass in QEMU; single-core fallback remains reliable.

### K3 — Hardware discovery and storage

- Enumerate PCI/PCIe devices safely.
- Parse ACPI tables and expose power/firmware information.
- Add AHCI and NVMe controller support, beginning with read-only identification and then read-only block I/O.
- Add GPT parsing and a simple initramfs.
- Add USB host-controller support only after PCI, DMA, and interrupt foundations are stable.

**Exit:** Discover and identify supported storage controllers across representative x86-64 systems and virtual hardware, then read explicitly selected test media without writes. No installer may format disks at this stage.

### K4 — Userland and system ABI

- Define a versioned syscall ABI and user/kernel boundary.
- Add ELF64 user-process loading, address-space isolation, and basic process lifecycle.
- Implement handles/file descriptors, pipes, IPC, and a minimal VFS.
- Build a small Nexus init process, shell, and service manager.
- Create a minimal C library only for the Nexus ABI; document what is and is not POSIX-compatible.

**Exit:** A user process can start, communicate with another process, read a ramdisk file, and exit without kernel corruption.

### K5 — Graphics, input, and networking

- Start with a framebuffer console and basic 2D drawing.
- Add keyboard and mouse input (USB HID after xHCI support).
- Add a basic window/compositor protocol.
- Add Ethernet before Wi-Fi; implement or port network components only after license and ABI review.
- Add DNS, TCP/IP, TLS, certificate updates, and secure time before browser networking.

**Exit:** Desktop prototype accepts keyboard/mouse input and can establish a verified HTTPS connection using a maintained TLS implementation.

### K6 — Nexus desktop and applications

- Implement Nexus login, desktop shell, launcher, settings, notifications, file manager, and power UI.
- Port the browser interface as a native Nexus application or a deliberately supported app runtime.
- Integrate the supplied `ai.html` as the AI UI, but do not treat an HTML file alone as a functioning AI backend. Document required network/API configuration and protect secrets.
- Add sandboxing, permissions, download isolation, and an update mechanism.

**Exit:** Browser can browse HTTPS sites, manage tabs/bookmarks/downloads, and invoke the configured AI service under the Nexus security model.

### K7 — Installer and first release

- Build a live environment with an explicit “Try Nexus” and “Install Nexus” flow.
- Detect disks and show exact model/capacity before destructive actions.
- Require a second confirmation before repartitioning; never silently erase.
- Support UEFI GPT and legacy BIOS boot installation.
- Add recovery media, install logs, rollback/recovery guidance, and SHA-256 manifests.
- Test installation and updates in virtual machines and on physical systems.

**Exit:** Independent testers can install, reboot, recover, and update without a terminal. UEFI and BIOS test reports are published separately.

## 5. BIOS + UEFI media design

Use one x86-64 kernel ELF and a bootloader configuration that supports both firmware paths.

- **UEFI:** FAT EFI System Partition / removable-media fallback path containing the x86-64 EFI boot application.
- **Legacy BIOS:** Limine BIOS stages, with a valid MBR/GPT boot arrangement.
- **ISO:** Build with a hybrid ISO toolchain and validate the ISO in both OVMF and SeaBIOS.
- **USB:** Publish a raw hybrid image where supported, plus clear instructions for writing it with Rufus or an equivalent imaging tool.
- **Secure Boot:** Not claimed in the first release unless the complete boot chain is signed, key enrollment is documented, and signature verification is tested.

Legacy BIOS support here means legacy firmware boot on an x86-64 processor; it does not mean support for 32-bit-only CPUs.

## 6. Multi-vendor physical hardware validation

No single laptop or desktop is the compatibility baseline. Build a rotating matrix that includes systems from multiple manufacturers and generations, Intel and AMD platforms, different UEFI implementations, and representative storage, graphics, network, USB, and audio controllers. The Dell Latitude 5410 may be one optional sample in that matrix, but it is not a required-only target or a compatibility definition. Record exact PCI IDs and firmware versions from each system before driver work.

Record these categories on each physical system as applicable:

- CPU model, CPUID features, and core topology.
- Intel integrated GPU PCI ID; framebuffer first, accelerated graphics later.
- NVMe/SATA controller and SSD model; read-only discovery before writes.
- Exact Wi-Fi and Bluetooth chipset; no generic assumption based on laptop model.
- Audio codec/controller, microphone, speakers, and headphone jack.
- USB-A, USB-C, xHCI, keyboard, touchpad, webcam, and card reader if present.
- ACPI battery, lid switch, brightness, thermal sensors, suspend/resume.
- UEFI boot, BIOS boot, reboot, shutdown, and recovery behavior.

No destructive install testing on the user's primary disk. Use a spare SSD or virtual disk until backups and recovery are verified.

## 7. CI and release gates

Create a separate GitHub Actions workflow for the original kernel. It should:

1. Build with pinned toolchain versions.
2. Treat warnings as errors for kernel-owned code where practical.
3. Run static analysis and unit tests for pure components.
4. Build the ELF kernel and hybrid ISO.
5. Boot UEFI using OVMF and legacy BIOS using SeaBIOS.
6. Capture serial logs and fail if the expected boot marker is absent.
7. Run memory allocator, exception, and boot-info tests.
8. Generate SHA-256 checksums and attach build metadata.
9. Upload clearly labeled artifacts with short retention for development builds.

A successful ISO build is not proof of hardware compatibility. Physical-hardware tests must be recorded separately.

## 8. Migration rules for the existing project

- Keep the current Debian 13 workflow available on `main` until the original-kernel path has independent, repeatable boot tests.
- Do not overwrite or relabel the existing Debian artifact as an original-kernel build.
- Preserve the existing Nexus Browser source and supplied AI HTML as application assets; audit and port them later.
- Separate reusable artwork, UX specifications, icons, and browser behavior from Linux/Electron-specific integration.
- Inventory every dependency in the existing source archive before porting. Classify each as reusable asset, portable source, OS-specific code, or unsupported binary.
- Do not claim “Linux-free” until the final kernel, boot image, userland, drivers, and runtime dependency inventory have been reviewed. A temporary Linux or FreeBSD build host does not make the installed OS a Linux/FreeBSD OS, but must be disclosed as a build dependency.

## 9. Main engineering risks

1. **Driver scope:** Intel graphics acceleration, Wi-Fi, audio, ACPI, USB, and power management are substantial work. Start with framebuffer and serial output.
2. **Browser scope:** A modern browser engine is itself a large platform. Treat it as a late milestone, not a kernel milestone.
3. **Security:** Process isolation, memory safety, filesystem permissions, TLS, updates, and recovery must be designed before public daily use.
4. **Boot portability:** BIOS and UEFI are separate paths and must have separate automated test jobs.
5. **Project scale:** A production-quality general-purpose OS is a multi-year effort. The first realistic deliverable is a small bootable kernel prototype, not a replacement for Windows or a mature desktop OS.

## 10. Current implementation status and next sequence

The original-kernel implementation lives on the separate
`nexus-original-kernel-roadmap` branch. The Debian-based prototype and its
workflow remain on `main`.

### Desktop and input foundation (in progress)

- A reusable 32-bit RGB framebuffer drawing library validates Limine
  framebuffer dimensions, pitch, pixel-format masks, and clips rectangle/text
  drawing to the supplied surface.
- The in-kernel Nexus shell renders a top system panel, welcome window,
  application tiles, and bottom dock. It now has separate Files, Browser, and
  Settings views, navigated with F1/F2/F3 and Escape. These views are early
  built-in screens, not full applications; Files has no filesystem browser and
  Browser has no network stack or rendering engine.
- The shell consumes queued keyboard and mouse events. Keyboard shortcuts
  change views; a mouse pointer and clickable home-screen tiles are implemented.
  The latest CI run compiles and boots this shell, but does not synthesize mouse
  clicks or prove pointer behavior on physical hardware. Redrawing the framebuffer
  for pointer updates is intentionally simple and will need optimization.
- The PS/2 controller driver configures keyboard and mouse ports with bounded
  controller waits, enables IRQ1/IRQ12 only for devices that acknowledge setup,
  parses three-byte mouse packets, and queues input events in a fixed-size
  interrupt-safe ring buffer. USB HID, modern touchpads, and wireless input
  remain unimplemented.
- CI checks the framebuffer shell and keyboard initialization in UEFI QEMU,
  and still boots the same kernel under legacy BIOS. The QEMU test proves
  device initialization and boot, not real physical keyboard/mouse coverage.

### Validated kernel foundation

- **K0 — Boot contract:** A freestanding x86-64 ELF kernel builds into a
  hybrid BIOS/UEFI ISO. The same kernel boots under OVMF and SeaBIOS.
- **K1 — Early CPU and memory:** The kernel installs exception IDT gates,
  consumes the Limine memory map and HHDM response, and allocates physical
  pages. The bootstrap allocator now has a bounded one-page DMA allocator;
  CI confirms an entire 4 KiB page can be allocated below 4 GiB.
- **K2 — Timer and cooperative scheduling:** The 8259 PIC/PIT path receives
  timer interrupts. A cooperative A-B-A-B-A-B scheduler test passes. Direct
  I/O APIC timer routing remains disabled after an earlier #GP; the proven
  PIC/PIT virtual-wire path remains active.
- **ACPI and PCI discovery:** RSDP/XSDT/RSDT/MADT parsing, read-only I/O APIC
  register probing, and PCI Configuration Mechanism #1 enumeration pass
  QEMU firmware tests. PCI BARs are decoded without BAR sizing or reassignment.
- **AHCI discovery:** The generic UEFI/Q35 profile reads AHCI CAP, GHC, PI, VS,
  and implemented-port link/signature registers. The legacy BIOS/PC profile
  currently exposes IDE.
- **NVMe read-only block-device API:** The generic UEFI/Q35 profile identifies
  controller and NSID 1, reports namespace capacity/LBA size, and registers
  `nvme0n1` through a bounds-checked read-only registry. The CI-only test build
  reads two sequential LBAs from a disposable QEMU image and verifies distinct
  signatures; the distributable ISO is rebuilt without the test-read option.

### Latest verified original-kernel build

CI run
[44878420894](https://github.com/LilGray-Code/Nexus/actions/runs/44878420894)
passed the full workflow: compilation, ELF/ISO verification, UEFI boot,
legacy BIOS boot, read-only NVMe block-device reads, GPT header and partition
entry CRC validation on a disposable test image, a clean distributable build,
and a final UEFI boot of that distributable image.

The CI-only GPT self-test uses a generated disposable 64 MiB QEMU disk image.
It contains a protective MBR, primary and backup GPT metadata, and one known
partition spanning LBAs 2048 through 4095. The parser validates the primary
header CRC and entry-array CRC, checks usable-LBA bounds, and discovers the
expected partition. The normal distributable ISO is built without the
NEXUS_STORAGE_SELFTEST option and does not automatically scan or read disk
sectors on boot.

The current parser is deliberately bounded: it supports 512-byte and 4096-byte
logical sectors, at most 128 entries and 64 KiB of entry data, stores at most
16 non-empty partitions, and exposes metadata only. It validates primary and
backup GPT metadata and both partition-array CRCs, requires a protective MBR,
and rejects overlapping partitions and duplicate partition GUIDs. It does not
mount a filesystem, interpret partition names, or write to storage.

The current CI profiles are deliberately generic rather than laptop-specific:
UEFI/Q35 with a qemu64 CPU and AHCI plus NVMe, and legacy BIOS/PC with the max
CPU model and IDE. Both profiles verify DMA32 page allocation. More QEMU memory
sizes, chipsets, and controller combinations remain planned.

These are still bring-up prototypes, not a daily-use operating system. The
allocator is monotonic and has no page-free operation or general heap.
Exception handling is fatal-only. The NVMe driver supports one in-flight
request at a time with a one-page transfer limit; there is no write support,
IOMMU/VT-d isolation, general DMA allocator, multi-namespace support, or
recovery path. AHCI does not yet issue ATA IDENTIFY or data commands. No
physical hardware compatibility is claimed until tests are recorded across
multiple vendors and generations.

### Next implementation sequence

1. Harden the read-only block interface with request ownership, bounded
   timeouts, controller recovery, and safe DMA lifetime management.
2. Validate backup GPT headers, partition-entry overlap, and malformed-table
   handling; expose partition metadata to a read-only Files application.
3. Add AHCI command-list/FIS/PRDT setup and ATA IDENTIFY, followed by
   read-only access to disposable test media.
4. Add IOMMU/VT-d awareness and a general-purpose DMA allocator before
   enabling broader bus-mastering device drivers.
5. Add a read-only filesystem, VFS, initramfs, and the first userland process.
6. Expand QEMU coverage across memory sizes, CPU models, chipsets, and USB,
   graphics, and network controller families.
7. Begin multi-vendor physical boot and read-only discovery testing; record
   exact hardware IDs, firmware, boot mode, and results for each system.
8. Build the window manager/compositor, app runtime, system services, installer,
   recovery, and update path before calling the OS a complete desktop release.

The current implementation has not been merged into `main`. A successful
QEMU CI run is not proof of physical compatibility.


### Interactive desktop shell work (prototype)

The custom-kernel desktop currently provides Home, Files, Browser, Settings,
Terminal, Store, and a dedicated installer view. Its shell supports mouse and
keyboard navigation, movable/resizable foreground app windows, left/right
snapping, maximize/restore/close, Start search, per-app window placement,
and up to four virtual desktops. Win+Ctrl+Left/Right switches workspaces,
Win+Ctrl+D creates one, and Win+Ctrl+F4 closes the active workspace.
Each workspace remembers its active shell view and per-app window geometry.
The installed-desktop QEMU USB-input test injects these shortcuts and checks
create/switch/close serial markers through the real shared input path.

This remains a framebuffer shell prototype, not a complete Windows-equivalent
desktop environment. App views are not independent top-level user processes;
there is no general user-mode window server, multi-process GUI compositor,
accelerated GPU-rendered desktop, or complete native application ecosystem.
QEMU verification does not replace testing on physical systems from multiple
vendors and firmware generations.


### Read-only GPT and Files-view progress

The bounded GPT parser now checks the protective MBR signature/type, primary
header CRC, backup header CRC and reciprocal LBA references, disk GUID and
partition-array metadata agreement, and both primary and backup partition-array
CRCs. It rejects invalid usable-LBA ranges, duplicate unique partition GUIDs,
overlapping partitions, and more than 16 non-empty partitions. It stores
metadata only and issues no write requests.

The desktop Files view now initiates a GPT scan only when the user opens Files
with F1. It displays the discovered partition count and first partition LBA
range for the first disk with a valid GPT. This is intentionally not a mounted
filesystem or a general file manager yet. The normal boot path does not
automatically read user disk sectors; the read occurs only after an explicit
Files action. CI run 44879132430 passed compilation, UEFI and legacy-BIOS boot tests, the NVMe/GPT self-test, and the final distributable ISO boot check. The distributable ISO is built without CI-only automatic disk reads.


### Read-only filesystem and VFS milestone (in development)

The original-kernel branch now contains a bounded FAT32 reader and a small
virtual filesystem interface. The FAT32 layer validates the BPB geometry,
supports 512-byte and 4096-byte logical sectors, follows bounded cluster
chains, lists short-name root entries, and reads file data in bounded chunks.
The VFS exposes root directory entries, read-only file open/read/close, and
case-insensitive 8.3 name matching. No create, rename, delete, write, or
format operation exists.

The desktop Files view is being switched to consume the VFS rather than call
the FAT32 implementation directly. It displays up to six root names and a
short text preview. CI uses a disposable GPT/FAT32 NVMe image with a README
file and a cross-cluster read test. This is not yet a full file manager:
subdirectories, long file names, FAT consistency recovery, multiple mounts,
write support, permissions, and user-mode file APIs are not implemented.


### Desktop terminal application

The framebuffer desktop now includes a keyboard-driven terminal view (F4).
Its bounded command set is read-only: `help`, `about`, `mem`, `uptime`, `ls`, `cat FILE`,
and `clear`. Directory listing and file reads go through the VFS and do not
modify storage. The terminal is currently a kernel-integrated shell, not a
separate ring-3 process; command history, pipes, scripting, permissions, and
a general executable loader remain future work.


### Ring-3 syscall progress

The user-mode bring-up test now exercises a restricted write syscall (number 2)
before exit (number 1). The first implementation accepts only file descriptor
1, a maximum 128-byte buffer wholly inside the explicitly mapped user code page,
and writes those bytes to the serial console. The CI boot test asserts the
user-originated marker. This is a deliberately narrow proof of syscall entry,
argument validation, and return to user mode; it is not yet a general process
ABI, safe arbitrary user-memory copy layer, ELF loader, or terminal device.


### User-copy and syscall hardening (current milestone)

The syscall write path now copies bytes from the active address space through
the kernel page tables instead of dereferencing the userspace pointer. The
copy routine checks lower-canonical user bounds, verifies PRESENT and USER
permissions at every paging level, handles 4 KiB, 2 MiB, and 1 GiB leaves,
and copies into a bounded kernel-owned buffer before serial output. Invalid
pointers return an error to the caller rather than halting the kernel. The
ring-3 test first submits a high-half kernel pointer and verifies rejection,
then submits a valid user string and exits with status 42.

This remains a narrow, single-threaded proof: the syscall copies at most 128
bytes, writes only to the serial console, and has no process-specific address
space object, file-descriptor table, page-fault recovery, or concurrent
memory-unmapping support. It is not yet a general user-copy implementation
for a preemptive multi-process kernel.


### ELF64 executable validation foundation

The kernel now has a bounded ELF64 parser for little-endian x86-64 ET_EXEC
images. It validates the ELF identity and machine, exact header layouts,
program-header table bounds, load-segment file/memory ranges, user virtual
address limits, power-of-two alignment rules, non-overlapping page ranges,
and the W^X policy. The entry point must fall inside an executable load
segment. Dynamic linking and ET_DYN/PIE are deliberately not accepted yet.

A boot-time in-memory fixture exercises a valid image plus malformed magic,
out-of-bounds file data, writable-executable segments, an invalid entry point,
and a truncated program-header table. CI now requires this validation marker
in both UEFI and legacy-BIOS boots and in the final distributable-ISO boot.

This is the executable-format validation layer only. It does not yet allocate
and map segment pages, zero BSS, establish per-process page tables, apply
relocations, resolve dynamic dependencies, or transfer control to a loaded
program. The next userland step is a bounded loader built on this parser,
followed by process lifecycle and IPC.


### ELF64 static executable loading (new implementation milestone)

The kernel now has a bounded static ET_EXEC loader layered on the ELF64
validator. It creates a private lower-half page-table root while retaining the
kernel's high-half mappings, allocates and zeroes pages for each validated
PT_LOAD segment, copies file-backed bytes, leaves BSS bytes zeroed, maps a
separate initial user stack page, and transfers control to the loaded entry
point in ring 3. The boot-time user-mode self-test is now packaged as a real
ELF64 executable and launched through this loader rather than being copied
directly into a hand-built code mapping.

The loader currently handles one bootstrap process, fixed-address static
ET_EXEC binaries, at most 16 load segments, no dynamic linker/PIE/TLS, and a
single fixed stack page. The physical allocator is still monotonic, page-table
and user-page reclamation is absent, and the process has no general
file-descriptor table or lifecycle manager. This proves the image-to-address-space-to-ring-3 path, not a general
multi-process runtime. CI boot assertions exercise the loaded program's
rejected kernel-pointer write, valid stdout write, and exit status.


### Hardware NX page protection

The user address-space mapper now detects the CPUID NX feature and enables
IA32_EFER.NXE before using the page-table execute-disable bit. ELF executable
segments are mapped user-readable and read-only; non-executable segments and
the initial user stack receive NX when the processor advertises support.
Processors without NX retain the parser's software W^X restriction, but do
not receive hardware execute-disable enforcement. The boot log reports
whether hardware NX is enabled. The BIOS/UEFI and final-ISO CI profiles now
require the ELF loader self-test marker after the ring-3 program exits.

This remains an early single-process implementation. It does not yet reclaim
address-space pages, handle page faults as recoverable process faults, switch
between multiple user processes, or provide a mature per-process resource
table.


### User address-space teardown and page reuse

The bootstrap physical allocator now has a bounded free-page stack. It validates
page alignment and allocator ownership, rejects double frees, reuses reclaimed
pages for normal and DMA-constrained allocations, and includes a boot-time
allocation/reuse self-test. The private user address-space destroy path walks
only the lower-half user page-table tree, frees mapped user pages and
intermediate tables, and refuses to destroy the active CR3. The ring-3 ELF
self-test now tears down its address space after returning to the kernel.

This is an early single-core reclamation path with a fixed 8,192-page free-list
capacity. It is not yet SMP-safe, does not provide per-page reference counts,
and cannot safely reclaim shared pages. The loader still supports a single
bootstrap process; preemptive multi-process scheduling remains future work.


### Stable initial syscall error handling

The first int 0x80 ABI now has named syscall numbers for exit and stdout write.
Unknown syscall numbers return -ENOSYS, an invalid output descriptor returns
-EBADF, and a rejected userspace buffer returns -EFAULT. A non-user invocation
is rejected without transferring control into an idle loop. The ring-3 test
program checks both -ENOSYS and -EFAULT before continuing to a valid write and
process exit; BIOS, UEFI, and final-image CI logs require the syscall ABI marker.

Only exit and serial-backed stdout write exist at this stage. File descriptors,
stdin, filesystem reads, process creation, signal/fault delivery, and a
userspace C runtime remain future work.


### Read-only file syscalls for user-mode programs

The initial descriptor-based file ABI now has open, read, and close calls backed
by the existing read-only FAT32/VFS mount. The current bootstrap user process
has eight descriptor slots starting at 3. Paths are copied using checked
user-memory access, directory separators are rejected, and absent volumes,
missing files, invalid descriptors, invalid destinations, and oversized reads
return negative errno values. Reads use a kernel bounce buffer and a checked
writable-user-page copy path. The underlying disk remains read-only.

The boot-time ELF program validates path-traversal rejection and the invalid
descriptor results from read and close without relying on the contents or
presence of a physical disk. This is not yet a
general filesystem ABI: there are no writes, subdirectories, long filenames,
per-process tables beyond the single bootstrap process, stdin, or device files.


The terminal now performs read-only volume discovery when the user explicitly
runs `ls` or `cat`, instead of requiring the Files view to have been opened
first. It still does not auto-scan disks on boot.


The ELF validator also caps aggregate PT_LOAD memory at 16 MiB. This bound is
checked before allocating any process pages and is covered by the parser
self-test, independently of the 128 KiB executable-file limit used by Terminal.


### On-disk ELF execution test

The disposable GPT/FAT32 CI image now contains a small static \`HELLO.ELF\`
program in its root directory. During the UEFI storage-selftest build, Nexus
mounts that image through the read-only GPT/FAT32/VFS path, opens the ELF by
its 8.3 filename, loads it into a private user address space, executes it at
CPL3, checks its stdout marker and exit status 7, closes process descriptors,
and reclaims the process pages. This verifies the complete read-only disk to
user-process launch path without writing to the test image or touching a
user's real disk. The release build does not auto-scan or execute files.


The BIOS QEMU profile has no attached storage disk, so its storage-enabled
build reports the on-disk ELF execution test as skipped rather than failing
the boot. The UEFI profile attaches the disposable NVMe image and must emit
the HELLO.ELF stdout and exit-status assertions; a mounted volume with a bad
or unlaunchable test file remains a hard test failure.


### First Intel E1000 Ethernet driver

The kernel now detects a small Intel 82540/82545/82546/82574-compatible PCI
device set, enables PCI memory decoding and bus mastering, maps E1000 MMIO
register pages, reads the MAC address registers, allocates DMA32 transmit and
receive descriptor rings plus packet buffers, and configures polling-mode
receive/transmit. The packet API sends and receives bounded Ethernet frames;
the boot path transmits a broadcast ARP probe. UEFI and BIOS QEMU profiles
attach an E1000 model using the user-mode network backend and require the
transmit-completion marker.

This is only the first hardware/data-link stage. It does not yet implement
Ethernet demultiplexing, an ARP cache, IPv4, DHCP, DNS, TCP, TLS, sockets,
interrupt-driven packet delivery, or a browser network stack. The current
driver supports one polling queue and a limited Intel PCI ID set; it is not
yet a general NIC framework or hardened against arbitrary DMA devices.


### Ethernet/ARP/IPv4/UDP foundation

A small software network layer now polls the E1000 receive ring, demultiplexes
Ethernet II ARP and IPv4 frames, validates IPv4 header checksums and lengths,
and maintains a bounded ARP neighbour cache. It answers ARP requests for the
local address once configured and exposes a bounded UDP transmit API for the
next DHCP/DNS stages. The Terminal `net` command reports whether an Ethernet
interface is active and whether an IPv4 address has been configured.

At this milestone no IPv4 configuration method is enabled yet, so the interface
will normally report that it has no IPv4 address. DHCP, DNS, TCP, TLS, IPv6,
sockets, and the browser network backend remain future work.

Terminal's `net` command now prints the DHCP-provided gateway alongside the
leased IPv4 address, while the network status API retains subnet-mask and DNS
server configuration for follow-on resolver and route work.


### DNS A-record resolver

The DHCP-provided DNS server can now be queried using bounded UDP DNS A-record
requests. The resolver validates response source, transaction ID, QR/RCODE,
question/answer bounds, compressed owner-name encodings, and A/IN record length;
it waits for ARP resolution and then polls the NIC until the configured timeout.
Terminal adds \`dns HOST\` to resolve a host name and display its IPv4 address.

This is not yet a general resolver: it handles a single synchronous A query,
one outstanding request, IPv4 DNS over UDP only, and no CNAME chase, AAAA,
search domains, caching, TCP fallback, or DNSSEC. TCP/TLS and the browser engine
remain unimplemented.


### Writable in-memory filesystem overlay

The VFS now layers a bounded writable RAM filesystem in front of the existing
read-only FAT32 volume. It supports up to 16 files, each up to 4 KiB, with
validated 8.3 names. RAM files are listed before on-disk files; open/read/size
work through the same VFS handle, so user-mode file syscalls can read RAM files
too. Create, replace, and remove operations affect only volatile RAM and never
issue disk writes.

Terminal adds \`touch NAME\`, \`write NAME TEXT\`, and \`rm NAME\`. The boot
self-test creates a RAM file, reads it back through the VFS, checks its
contents, and removes it. These files do not persist across reboot; persistent
writable storage still requires a safe filesystem journal and block write path.


### TCP client and basic HTTP transport (early milestone)

The E1000/IPv4 stack now has a single-connection, polling TCP client with a
bounded handshake timeout, peer/address/port validation, TCP pseudo-header
checksum validation, an in-order receive buffer, ACK handling, and orderly
local close. The terminal command `http HOST` resolves an IPv4 address, opens
TCP port 80, sends a small HTTP/1.0 GET request, and prints a bounded response.
DNS and TCP neighbor resolution use the correct on-link router when the target
is off-subnet, and ARP probes are throttled while waiting.

The TCP client now retries a dropped SYN with a bounded timer, and data
writes use a one-outstanding-segment stop-and-wait policy: each segment is
retransmitted a bounded number of times until its exact acknowledgement is
received. Larger writes are split into 1,200-byte segments. If retry exhaustion
occurs, the connection is failed and closed instead of silently advancing the
send sequence. A new host-side mock-peer test drops the first SYN and first
transmission of every data segment, verifies byte-identical retransmission,
checks multi-segment writes, and checks the bounded no-ACK failure path.

This is still not a production TCP implementation. Congestion control,
out-of-order receive reassembly, partial ACK handling, robust FIN/TIME-WAIT
states, IPv6, sockets, TLS, certificate verification, and a browser renderer
remain unimplemented. Stop-and-wait is intentionally conservative and is not
a substitute for a full TCP congestion-control implementation.

### VFS-backed Files view and RAM overlay

The Files view refreshes from the unified VFS when opened and after terminal
commands. It can display and preview the RAM filesystem even without a mounted
disk, and shows disk-backed entries alongside the RAM overlay when FAT32 is
mounted. RAM files remain volatile; disk media remains read-only.


### Nexus Browser first interactive network view

F2 now opens a keyboard-editable browser address field. Entering a host or
host/path performs DNS A lookup, establishes the bounded TCP client connection
to port 80, sends a small HTTP/1.0 GET request, and displays a bounded plain-text
view of the response body with basic HTML tag stripping. Backspace edits the
address and Escape returns to the desktop. This confirms the browser screen can
use the kernel network stack rather than relying only on the Terminal command.

This is a deliberately limited HTTP text viewer, not a modern browser. It has
no HTTPS/TLS, certificate validation, HTML layout, CSS, JavaScript, cookies,
tabs, downloads, history, bookmarks, renderer process, or network security
sandbox. It must not be used to submit passwords, tokens, or other private
information. The release browser milestone remains blocked on maintained TLS
and certificate verification, a proper renderer, app isolation, and a safe
browser-engine integration plan.

The Settings tile now displays live memory totals/free memory, uptime, Ethernet
and DHCP state, leased IP/gateway/DNS values, and whether the VFS is using a
read-only FAT32 volume with RAM overlay or volatile RAM alone. It is a system
status page; persistent settings, power management, and hardware controls are
not yet implemented.

### Timer-preemptive kernel-thread scheduler

The fixed-size kernel-thread scheduler now includes the main thread in its
round-robin run queue and is preempted from the PIT IRQ path after the PIC EOI.
The context switch preserves each suspended call chain, including interrupt
frames. Interrupt-enable state is tracked per suspended thread so a thread
resumed inside an interrupt handler does not accidentally enable nested IRQs.
New threads are started with interrupts enabled; voluntary yields preserve the
call site's original IF state. Threads can be created after scheduler start
until the fixed four-worker slot capacity is consumed.

The boot test now runs two CPU-bound workers that wait for timer ticks without
calling yield. The main thread blocks with HLT while PIT interrupts time-slice
the workers; CI requires the A/B trace and completion counts. This verifies
preemptive **kernel-thread** scheduling on the single boot CPU.

This is not yet a user-process scheduler. Ring-3 programs are still launched
synchronously; their syscall state, file descriptors, CR3/TSS stack ownership,
page-fault recovery, and address-space context are not yet stored per runnable
process. SMP, priorities, blocking queues, wait/exit semantics, thread
cancellation, and stack reclamation are also future work.

### Guarded NVMe write and flush path

The common block-device registry now distinguishes read-only and writable
devices and exposes bounded write and flush callbacks. NVMe supports the NVM
Write (opcode 0x01) and Flush (opcode 0x00) commands with completion validation,
using the existing one-page DMA buffer. The production/release build continues
to register NVMe as read-only. Only the CI storage-selftest build registers the
disposable QEMU image as writable.

The CI image generator intentionally leaves LBA 100 unused and unallocated,
before the FAT32 partition at LBA 2048. The self-test saves that logical block,
writes a deterministic pattern, flushes, reads back and checks it, restores the
saved block, flushes again, and verifies restoration. No GPT metadata,
partition metadata, FAT32 structures, or files are targeted. This is a driver
and test-path foundation, not a persistent writable filesystem: FAT32 writes,
a journal, crash recovery, explicit volume selection, permissions, and a safe
installer remain necessary before normal users' disks can be modified.

### Dedicated NexusFS persistent data partition

The disposable CI GPT image now contains a second, dedicated partition with a
Nexus-specific GPT type GUID. A new bounded NXFS implementation mounts only
that partition type, validates mirrored superblocks and per-file metadata
checksums, stores files in fixed double-buffered extents, and uses a one-block
write-ahead journal. File updates write the inactive data bank and flush it
before committing the metadata journal; mount replays a valid pending journal
and verifies data CRCs. Delete is journaled as a tombstone. Capacity is 16
files, up to 16 KiB each, with no directories or allocation outside the fixed
slots.

CI now formats a fresh NXFS volume in the disposable image and tests create,
read, overwrite to the alternate bank, delete, and simulated recovery from a
journal record written before the metadata update. The UEFI storage test also
retains the independent reserved-LBA NVMe write/flush/restore test.

This is an experimental persistent store, not a general-purpose filesystem or
installer. It is not yet integrated into the user-facing VFS/Files view, has no
directory tree, free-space allocator, repair utility, encryption, permissions,
or robust multi-crash journal replay. Release NVMe registration remains
read-only until a dedicated NXFS partition has been explicitly selected and
the installer/update/recovery flow is ready.

### NexusFS through the unified VFS and Files application

The VFS now exposes files from a mounted NexusFS data partition in addition
to volatile RAM and FAT32. Directory enumeration, open, size, and read use the
same VFS handle abstraction for all three backing stores. The Files screen's
explicit GPT scan mounts a recognized NXFS partition and the FAT32 volume
without automatically scanning user disks during boot. Settings distinguishes
a read-only NexusFS mount from a writable one. Terminal adds `save NAME` to
copy a volatile RAM file into NXFS when a writable volume is mounted.

The UEFI disposable-disk self-test now mounts NXFS through the VFS, creates a
temporary file, opens and reads it through VFS, checks the contents, then
removes it. The regular release NVMe block device remains read-only, so
persistent writes are not enabled on normal release images. A safe installer
and explicit user-volume preparation still need to be implemented.


### Writable-file removal in the VFS and desktop

The VFS now exposes a guarded file-removal operation for its writable stores.
It removes a volatile RAM overlay first, then permits a persistent NexusFS
tombstone only when the explicitly mounted block device is registered writable.
It never deletes FAT32 files. The RAMFS self-test now verifies that a removed
file cannot be reopened.

The Files view exposes Delete for the selected file, and the Terminal `rm`
command uses the same VFS operation. A read-only or unsupported target is
refused. This does not change the release policy: normal release NVMe devices
remain read-only, and no user disk is modified automatically at boot.

The latest development commits are being checked by the dedicated BIOS/UEFI
GitHub Actions workflow. This feature is not considered complete until the
updated build and both firmware boot tests pass.


### Bounded user-mode file-write syscall

The initial ring-3 syscall ABI now includes a file-write operation. A program
passes a validated 8.3 filename, a userspace buffer, and a byte count. The
kernel copies the path and payload through checked user-memory access, rejects
path separators and unterminated/oversized names, and caps a single write at
the 4 KiB RAM overlay limit. The VFS routes writes to an explicitly mounted
writable NexusFS volume when available; otherwise it uses volatile RAMFS.
FAT32 is never writable through this call. An error on an explicitly writable
NexusFS device is returned rather than silently downgraded to RAM.

The VFS self-test now exercises the generic write path and reads the result
back through the unified VFS, checking the expected backing store (NexusFS
when writable, RAMFS otherwise) before removal. User-mode open now accepts any
mounted VFS store, including RAM-only/NXFS-only systems, rather than requiring
a FAT32 mount.

This is still a single-bootstrap-process ABI. There are no per-process file
descriptor tables, create/open flags, append semantics, directories, access
controls, or full POSIX compatibility. The 4 KiB syscall limit and 8.3 names
are intentionally conservative; persistent storage still requires an
explicitly prepared and mounted NexusFS partition.


## 11. Product direction reaffirmed: fully custom Nexus OS

The target is a genuinely independent OS, not a rebranded distribution. The
installed runtime must contain no Linux or FreeBSD kernel, userland, init
system, package manager, or distribution installer. A host toolchain may be
used to compile and assemble Nexus, but host utilities must not become runtime
dependencies. The old Debian prototype is historical only and must not be used
as the base for the target ISO.

The first release remains x86-64, with Limine as the reviewed third-party
bootloader and one Nexus kernel image supporting UEFI and legacy BIOS. Limine
does not make the OS a distribution; it is the boot-stage component specified
for this project.

The custom installer is specified in installer/README.md. It is a first-party
graphical application in the Nexus live environment. It owns disk discovery,
partition planning, NXFS formatting, system deployment, Limine installation,
first-boot setup, and recovery. It must not wrap or invoke Debian Installer,
Calamares, Subiquity, Anaconda, or Linux disk utilities.

### Installer implementation order

1. Complete stable block-device identity and read-only geometry/sector access.
2. Extract GPT parsing into reusable tested code and implement a pure,
   side-effect-free partition planner.
3. Implement a general block-write API with flush and read-back semantics;
   keep it disabled for normal boot until disposable-disk fault tests pass.
4. Finish durable NXFS format, mount, checker, and crash-consistency behavior.
5. Implement a journaled installer engine and image deployment with hash
   verification.
6. Add Limine BIOS/UEFI target-disk installation and verify installed-disk
   boots in SeaBIOS and OVMF.
7. Build the full-screen graphical wizard on the Nexus framebuffer/window and
   input foundations, including two-step destructive confirmation.
8. Add interrupted-install recovery, upgrades, rollback, and multi-vendor
   physical hardware validation.

The installer must remain read-only/preview-only until the write, filesystem,
and recovery gates are satisfied. Do not add a placeholder that formats real
disks, and do not claim an installer exists merely because a welcome screen
renders.

### Current installer status

Implemented and host-tested foundations:

- `installer/partition_plan.c`: pure UEFI/BIOS GPT partition planner with
  512-byte and 4Kn support, alignment, bounds, and overflow checks.
- `installer/gpt_image.c`: protective MBR plus primary/backup GPT metadata
  serializer, type GUIDs, mirrored entry arrays, and CRC32 headers.
- `installer/gpt_install.c`: guarded metadata transaction requiring two
  confirmations and target-safety flags; backup-first write order, flush,
  read-back verification, and injected mock-I/O failure tests.
- Kernel desktop **Install F5** preview: displays selected block device,
  capacity, sector size, and UEFI/BIOS layout without writing to disk.

These installer modules and their mock-disk tests run in CI. The GPT
transaction is not yet connected to the kernel's real block-device write path
or invoked by the desktop. The release NVMe device remains read-only. The
current desktop is still a framebuffer shell, not a full userland window
manager.

Still missing are a stable device-identity and mount-state service, production
write authorization, integration of the GPT transaction with the kernel,
NXFS format/check/recovery for installation targets, system-image deployment,
Limine target-disk setup, first-boot provisioning, a complete graphical wizard,
and interrupted-install recovery. The current ISO therefore contains an
installer preview, not a functioning disk installer.

### Release gate

A Nexus installer release is complete only when an independent tester can,
without a terminal:

- boot the live image in both UEFI and legacy BIOS modes;
- inspect disks and understand the proposed layout before writing;
- install to a disposable target using explicit confirmation;
- reboot from the installed disk into the Nexus login/desktop;
- preserve the user-data partition during a system upgrade;
- recover from an interrupted or failed install; and
- verify installation logs and system-image hashes.

The test suite must cover multiple QEMU disk/controller profiles and a rotating
physical matrix from multiple vendors. The Dell Latitude 5410 is optional as
one sample only, never the sole compatibility target.


### Persistent Files operations

- NXFS regular files can be renamed or moved to another existing or new
  directory path using a single journaled metadata-record update. Directory
  moves remain disabled because the current one-record journal cannot atomically
  rewrite a directory and all descendants.
- NXFS copies stream one logical block at a time from the source slot into a
  free destination slot. The source CRC is recomputed during transfer; data is
  flushed before a journaled destination entry makes the copy visible.
- The VFS exposes rename, copy, and move operations and refuses writes through
  read-only FAT32 mounts. RAM-only operations remain limited to volatile RAM.
- The Files screen exposes R (rename), C (copy), and M (move) for selected
  regular files. A simple target name means the current directory; a path
  containing a slash is resolved relative to the NXFS Data-volume root.
- Host integration tests cover nested cross-directory move, rename, duplicate
  destination rejection, and an 8,193-byte streamed copy across multiple
  blocks that remains readable after remount. These tests do not replace
  physical power-loss testing or controller fault injection.


## 12. Desktop shell progression and application compatibility

The original-kernel desktop now has a consistent window-bounds calculation
shared by rendering and input hit-testing. App windows can be moved and resized
from the lower-right grip, snapped to the left or right half by dragging to a
screen edge, and maximized by dragging to the top edge. The shell provides
Alt+Tab / Alt+Shift+Tab app-view cycling, Alt+F4 close, Win+Arrow placement,
Win+E for Files, Win+I for Settings, Win+D for Home, and Ctrl+Esc / Win for the
Start launcher.

This remains a single-foreground-view shell. It does not yet have independent
app instances, a true overlapping multi-window compositor, virtual desktops,
GPU acceleration, or persistent personalization settings. Window-management
input and geometry changes must continue to pass BIOS/UEFI QEMU boot tests
before release claims are updated.

### Software compatibility is a separate engineering program

Nexus is not currently binary-compatible with Windows. The bounded ELF64
process test proves only that a Nexus-format ELF test program can execute in a
ring-3 address space. It does not provide the APIs expected by existing
desktop applications.

The compatibility path is therefore staged:

1. Stabilize the versioned syscall ABI and per-process address spaces,
   scheduling, handles, file descriptors, signals/exit semantics, and IPC.
2. Build the Nexus userland: a C runtime, filesystem utilities, dynamic loader,
   service manager, package format, and documented POSIX-like surface where
   practical.
3. Establish a native graphics/window protocol, compositor, input/focus model,
   audio services, and stable application SDK.
4. Add maintained portable runtimes and toolkits against the Nexus ABI, with
   conformance tests and a published application compatibility matrix.
5. Only after those foundations, evaluate a PE/COFF loader and a Win32
   compatibility subsystem. This is a large, multi-year-class scope by itself;
   it is not achieved by changing the desktop theme or merely loading PE files.

A Windows compatibility layer would still need extensive API behavior, system
DLL replacements, graphics/audio/input integration, installer support, and
per-application testing. Hardware drivers, kernel-mode Windows drivers, and
DirectX behavior are especially separate from ordinary user-mode application
compatibility. Do not claim support for "all software"; publish exact tested
applications and limitations.


### Persistent desktop preferences and searchable app launcher

The Settings view now stores its dark/light theme and accent palette in a
small versioned `NEXUS.CFG` record in the root of the NXFS Data volume. The
record has a fixed length, magic/version bytes, bounded enum values, and a
checksum before preferences are applied. Root-scoped VFS APIs keep this
operation independent of the current Files directory and never write FAT32.
When no writable NXFS Data volume exists, the preference is stored in the
volatile RAM overlay and the Settings page reports that it will not survive a
reboot.

To preserve the rule against automatically scanning user disks at boot,
Settings and Files trigger the existing explicit storage-discovery path; the
preference record is loaded after that volume scan. A later boot therefore
loads the stored preference when the user first opens Settings or Files,
rather than silently mounting/scanning storage during early boot.

The Start launcher now filters the available app catalog as the user types,
supports Up/Down selection, Backspace editing, Escape dismissal, and Enter to
launch the selected match. Search terms cover app names and practical aliases
such as Files/Explorer, Web/Browser, Settings/Personalization, and
Install/Drive. These are native in-kernel shell controls; they do not claim a
Windows API or third-party application compatibility runtime.


### Per-app window placement memory

The single-foreground desktop now stores a bounded window-state record for
each of its five app views. Switching to another app or minimizing preserves
the previous view's custom size, position, snap state, and maximized state;
activating its taskbar tab restores that placement. Closing a view invalidates
its remembered placement. The taskbar draws a small marker for inactive app
views with saved placement. These records are session-only and do not turn the
single-foreground shell into a simultaneous multi-window compositor.


### Current-folder filename filtering in Files

The Files application now includes a bounded ASCII case-insensitive substring
filter over the current directory listing. `Ctrl+F` focuses the search field;
typing updates the visible index list without mutating the underlying VFS
cache, Enter leaves search mode, Backspace edits the query, and Escape clears
the query. Mouse selection and keyboard navigation operate on filtered-result
indices which are mapped back to the original sorted VFS entries before
open/edit/delete/rename/copy/move operations. Sorting preserves the selected
filename through the filtered view.

The filter uses the existing maximum 128-entry Files cache and does not walk
subdirectories or recursively scan an entire volume. A folder change or parent
navigation resets the query so a search cannot silently carry into a different
directory. The host-side file-list tests cover case-insensitive matches,
extension fragments, empty queries, no-match results, and invalid bounds.


### Files-native ELF launch action

The Files view exposes a Run ELF action and `Ctrl+Enter` for the selected
regular file. It routes through the same validated VFS read, ELF64 parser,
user address-space loader, and CPL3 execution path used by the existing
process manager. The Files page reports the process ID and exit status, or a
bounded error reason when the program cannot be loaded. The file is opened
read-only and is not modified by launch.

This is a synchronous bootstrap execution path: the foreground shell pauses
until the native program exits, user memory is reclaimed, and the process
record becomes EXITED. It is not yet an independent background process
scheduler, terminal emulator attached to the user process, package manager,
or Windows PE/COFF compatibility layer. Process image size and process-name
limits remain enforced by the existing ELF/process subsystem.


### Bounded native process console capture

The user-mode `write` syscall now appends validated user-memory payloads to a
256-byte kernel-owned output buffer while preserving the existing serial
diagnostic output. The buffer is reset for each synchronous user-mode run and
can be copied through a capacity-checked API with an explicit truncation flag.
The Files Run ELF action displays the latest captured output (bounded to its
visible UI buffer), process ID, and exit status. The boot-time ring-3 self-test
now verifies both its exit code and its captured `NEXUS USER MODE` output.

This is a small synchronous console bridge, not a terminal device, pipe system,
per-process descriptor table, or concurrent process I/O service. Only output
written through the current user-mode `write` syscall is captured. The process
still exits before the desktop regains control.


### First-party native application SDK and compiled-ELF integration test

A small freestanding C SDK now lives in `userland/`. It documents and wraps
the current x86-64 `int 0x80` ABI (exit, write, open, read, close, and
file-write). A sample static ELF application is compiled from C plus a minimal
`_start` assembly entry point. It opens `README.TXT`, reads and verifies a
bounded payload, closes the descriptor, writes a success message, and exits
with status 7.

The BIOS/UEFI CI workflow compiles this program using the repository's native
SDK Makefile and embeds the actual compiled ELF into the disposable GPT/FAT32
test volume. The image builder constructs a bounded two-cluster FAT32 chain
for the 571-byte ELF. The kernel storage self-test loads that file from VFS,
validates the ELF program headers and W^X mappings, enters CPL3, exercises
open/read/close/write, verifies the program output and exit status, and reclaims
the process address space. The image generator retains the old hand-built ELF
only as a fallback for standalone invocation; CI explicitly supplies the
compiler-built SDK executable.

This provides a repeatable path for building Nexus-native applications, but
does not yet supply a full libc/POSIX environment, dynamic loader, background
concurrent process scheduler, GUI SDK, graphics/audio services, or Windows
binary compatibility. The current app test remains a single synchronous
process.


### Syscall ABI version negotiation

The initial syscall surface now exposes ABI version 1 through syscall number 7.
The first-party SDK provides `nexus_abi_version()`, and the compiler-built
sample checks the returned value before exercising file and console calls.
The native SDK host workflow compares the kernel and SDK syscall number/version
definitions so the two interfaces cannot silently drift. Future incompatible
changes must increment the ABI version and update both headers together.


### Native SDK VFS write-and-readback coverage

The compiled `HELLO.ELF` SDK sample now exercises syscall 6 as well as
open/read/close and console output. It writes a short `HELLO.OUT` file through
the VFS, reopens the file, reads the entire payload, compares every byte, and
only then emits its success message and exits with status 7. The boot-time
desktop process self-test checks this success output and exit status. The
existing VFS policy remains in force: writes go to explicitly writable NXFS
when available, otherwise the volatile RAM overlay; read-only FAT32 is never
modified. Running the sample leaves `HELLO.OUT` in the current writable
namespace (persistent on NXFS, volatile on RAMFS).


### Bounded browser Back/Forward history

The browser now has an allocation-free 12-entry URL history. Explicit
navigations record the current address; duplicate current URLs do not create
repeated entries. Navigating Back or Forward restores the address and reloads
it through the existing HTTP-only fetch path. Visiting a new URL after going
Back discards the old Forward branch, and appending beyond the capacity evicts
the oldest entry. Keyboard shortcuts are Alt+Left and Alt+Right. The history
is session-only and is reset on desktop initialization.

A standalone host test covers basic movement, forward-branch truncation,
duplicate suppression, capacity eviction, invalid/oversized URLs, and
destination-buffer bounds. This improves navigation usability but does not add
TLS, CSS layout, JavaScript, cookies, tabs, or a modern browser engine.


### Wi-Fi driver callback state ordering

The generic Wi-Fi state manager now enters SCANNING or CONNECTING before
invoking the hardware driver's callback. This preserves results when a driver
publishes scan results or reports CONNECTED synchronously before its callback
returns; the old post-callback assignment could overwrite those completed
states. The host Wi-Fi tests exercise both inline-completion paths. This is a
state-machine correctness improvement only: Nexus still has no registered
wireless chipset driver or firmware, so live scanning and association are not
yet available. The kernel now has a fail-closed RDRAND-backed random-byte API,
and the WPA2 supplicant has an initializer that generates its own fresh SNonce
through that API. The RNG has no timer/counter fallback; unsupported CPUs or
instruction failures return failure and clear partial output. This supplies a
cryptographic randomness boundary for later TLS and Wi-Fi integration, but it
is not a seeded kernel DRBG or a replacement for a maintained TLS library.


### Reusable native application runtime library

The first-party SDK now builds a static `libnexus.a` from an allocation-free
runtime module. It contains bounded memory/string helpers, `nexus_write_all`
(which handles short writes and refuses zero-progress loops), `nexus_puts`,
`nexus_read_file` (which joins partial reads, detects capacity overflow, and
closes the descriptor on every path), and `nexus_write_file` through syscall 6.
The sample app links this archive for README reads, HELLO.OUT write/readback,
and console output. Link order is sample object files followed by the runtime
archive; function-section garbage collection keeps unused helper code out of
the static executable.

A host-only syscall shim is selected only by `NEXUS_USERLAND_HOST_TEST`.
Strict host tests simulate partial reads, short writes, EOF, overflow,
missing files, close errors, file write/readback, and memory/string operations.
Production binaries keep the real `int 0x80` assembly syscall path. The
standalone SDK workflow runs these tests before building the static ELF and
verifying its FAT32 cluster chain.

This remains an early runtime, not libc/POSIX: no heap allocator, formatted
stdio, directory descriptors, background process API, dynamic linker, shared
libraries, or Win32 layer are claimed. All buffers are caller-owned and
capacity-bounded.


### Bounded native formatted console output

The SDK runtime now includes `nexus_printf()` with an intentionally small
format subset: `%%`, `%c`, `%s`, `%d`/`%i`, `%u`, `%x`/`%X`, and `%p`. Numeric
widths up to 32 and zero padding are supported. Formatting uses a fixed
512-byte stack buffer and rejects unsupported specifiers, oversized widths,
and output overflow rather than allocating memory or overrunning a caller
buffer. The final write uses the existing short-write-safe console routine.
The host syscall-shim tests cover mixed conversions, zero padding, invalid
formats, and short-write completion. This improves native application
usability but is not a full C standard library or POSIX stdio implementation.


### Native formatter exercised by the actual ring-3 application

The compiler-built `HELLO.ELF` sample now calls `nexus_printf()` from ring 3,
including a `%04u` zero-padded numeric conversion. The desktop self-test
compares the complete captured output (`FORMAT=0023`) rather than merely
checking that the process returned. This verifies that the formatter is linked
into a real Nexus application and that the formatted bytes cross the syscall
boundary correctly. The disposable FAT32 builder and read-back test now allow
up to eight clusters so the larger sample remains bounded while exercising a
real multi-cluster executable.
