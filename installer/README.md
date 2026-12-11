# Nexus Installer

**Status: QEMU-validated installable engineering prototype.** The
distributable BIOS/UEFI ISO boots directly into the dedicated Nexus installer;
the installed drive boots the separate Nexus desktop. The repository's
disposable-disk QEMU install, installed-startup, and recovery workflows are
being used to validate this path. Physical-PC installation and recovery remain
unverified.

## Product boundary

This is a first-party installer for the Nexus freestanding x86-64 kernel. It
does not launch Debian Installer, Calamares, Subiquity, Anaconda, Linux
utilities, or another distribution's package manager.

The installed runtime currently consists of the Nexus kernel and its integrated
desktop/system features, plus a separate NXFS user Data volume. The System
partition receives `KERNEL.ELF`, `SYSTEM.MAN`, and `README.TXT`. The
desktop, terminal, file browser, settings, and early HTTPS-capable text
browser are currently kernel-integrated; this is not yet a separate full
userland or a production desktop application environment.

## Installer-only ISO and installed startup

The distributable ISO is an installer medium, not a live desktop image. Its
Limine menu has a single **Install Nexus OS** entry and starts the dedicated,
full-screen installer session by default. The ISO does not offer or display
the regular Nexus desktop, taskbar, workspace, or desktop shortcuts while
installation is in progress. Last-entry memory is disabled so firmware cannot
silently select a previously used desktop entry.

The installer requires a target disk selection, exact stable-device-ID
confirmation, and a separate typed `ERASE` confirmation before any
destructive write. It excludes the installer boot medium and rejects
ambiguous or mounted targets. After a successful install, the target disk
receives its own Limine configuration with a single **Nexus OS - Installed
Desktop** entry and the `nexus.mode=desktop` boot argument.

When installation completes, shut down or restart, remove the installer USB,
and boot from the newly installed drive. That drive starts the normal Nexus
desktop; the installer environment remains on the separate USB ISO and is not
part of the installed system's boot menu.


## Firmware boot-menu visibility

UEFI installations place the x86-64 loader at the standard
fallback path `\\EFI\\BOOT\\BOOTX64.EFI` on the EFI System Partition and
keep the installed Limine configuration on that same partition. The release
test cold-boots the completed install from an NVMe disk with OVMF after
detaching the installer ISO. Firmware vendors choose their own display label:
the entry may appear as **UEFI OS**, **UEFI: <drive model>**, or by the drive
model rather than the text “Nexus OS”. Nexus currently does not create a
custom UEFI `Boot####` NVRAM entry or change `BootOrder`; where firmware does
not auto-discover the fallback loader, use its one-time boot menu or “Add Boot
Option” facility and select `\\EFI\\BOOT\\BOOTX64.EFI` on the installed
EFI System Partition.

Legacy BIOS has no standardized per-operating-system NVRAM entries. The
installed disk is made bootable by installing Limine's BIOS MBR stage and its
stage-2 payload in the GPT BIOS Boot partition; firmware normally lists that
device by its hardware model. Select the installed drive in the BIOS boot
menu or set it first in the boot priority list. The release test cold-boots
the completed SATA/AHCI installation with SeaBIOS after removing the ISO.

## Current installer flow

The installer-only ISO starts directly in the graphical installer. It discovers
eligible block devices and opens the complete detected-drive list immediately,
so users do not have to find or open a hidden selector. Each row shows the
kernel device name, shortened model, capacity, transport, and safety/readiness
status; clicking a row selects it, while Up/Down and Enter provide keyboard
selection. The selected drive's full model and stable hardware ID, sector size,
firmware mode, and partition-layout preview are then shown before confirmation. A
destructive install is blocked until the user confirms the selected device's
stable identity and separately types `ERASE`. The kernel revalidates the
device immediately before each destructive stage. The live boot medium,
mounted devices, and devices with ambiguous identity are rejected.

**The selected target disk is erased and repartitioned.** Only proceed after
checking the exact model, capacity, and stable device identity, and after
backing up all important data.

## Disk layout

The installer creates a GPT partition table. UEFI installs include:

1. **EFI System Partition** — FAT32, containing the Limine UEFI loader,
   configuration, and required BIOS boot support files.
2. **Nexus System** — NXFS, containing the installed kernel and system
   manifest/readme.
3. **Nexus Recovery** — a separate reserved partition for redundant,
   checksummed installer transaction-journal records.
4. **Nexus Data** — NXFS, used by the installed Files view for persistent
   user files.

Legacy-BIOS and dual-firmware layouts also contain a BIOS Boot partition for
the Limine BIOS stage. The same installed kernel and Data volume are used by
both firmware boot paths. Secure Boot is not supported.

## Platform firmware and machine inventory

At boot, Nexus records the firmware interface reported by the bootloader and
validates the ACPI RSDP and SMBIOS entry point checksums. The bounded SMBIOS
reader walks the advertised table length and extracts BIOS vendor/version/date,
system manufacturer/product/version/SKU/family, baseboard identity, chassis
type, memory-array maximum capacity, populated DIMM count, slot count, installed
memory capacity, and reported/configured module data rate in MT/s (including
extended high-rate fields). It does not display
hardware serial numbers or system UUIDs. Malformed or truncated SMBIOS tables
are reported as incomplete instead of being treated as a complete inventory.
The installed-memory figure is firmware-reported physical capacity; it does
not claim that the kernel can currently address or allocate all of that memory.

The ACPI inventory records whether the firmware supplied an XSDT or RSDT and
catalogues root-table entries whose common ACPI header length and checksum pass,
including FADT/DSDT, MADT, MCFG, HPET, SSDT, SRAT, SLIT, Intel DMAR, AMD IVRS,
PPTT, TPM2, BGRT, WSMT, BERT, HEST, EINJ, ERST, HMAT, NFIT, PCCT, SPCR, WAET,
ECDT, WDAT, LPIT, MSCT, MPST, SBST, DBG2 and IORT where present. DSDT
discovery follows the FADT pointer and validates its ACPI table checksum.
Only tables with dedicated parsers receive deeper structure validation; the
remaining entries are identified by signature and checksum, not interpreted.
This is description-table discovery only: Nexus does not execute AML or claim
that a detected table means its related hardware feature is implemented. The Terminal `firmware` command and the hardware overview expose
the discovered platform details; the installer preflight shows the detected
firmware vendor, ACPI capability-table inventory, and memory summary on taller
display sizes. The installer defaults its target layout to the mode used to
boot the installer.

Nexus does not flash or update system firmware, enroll Secure Boot keys, or
manage Secure Boot; Secure Boot is not supported. On a successful UEFI install,
the installer attempts to register a nonvolatile UEFI Boot Manager entry named
**Nexus OS** and move it to the front of `BootOrder`. The entry targets the
installed EFI System Partition and the standard
`\\EFI\\BOOT\\BOOTX64.EFI` loader. That fallback loader is always installed
even when firmware denies NVRAM writes or its variable store is full, so the
disk can still be selected through a generic **UEFI OS** or disk entry. Legacy
BIOS has no UEFI-style named NVRAM entries; it lists the physical drive model
as a boot device and starts Nexus through the installed Limine BIOS stage.
UEFI registration is best-effort and never turns an otherwise successful disk
deployment into a failed install. Physical firmware menus vary by vendor and
still require validation across real PCs.

ACPI sleep/resume, battery and thermal zones, fan control, power buttons, TPM
commands, and IOMMU activation still require their own validated drivers and
security checks. Firmware table presence is never treated as proof that those
features are operational.

## Storage and deployment

The installer uses the kernel's block-device interfaces. The current virtual
test targets include NVMe and AHCI/SATA. The AHCI path identifies ATA devices
and registers guarded writes when flush support is available. These storage
paths are exercised using disposable QEMU disks; this does not certify every
physical NVMe/SATA controller or firmware implementation.

The installer formats the System and Data NXFS volumes separately, copies the
kernel and boot payloads, and records each completed transaction phase in the
Recovery partition. The ordinary kernel build remains write-locked. Destructive
write support is enabled only for the installer-enabled release build after
the test workflow builds the candidate.

The installed Files view mounts the NXFS Data partition following the
Recovery partition. It does not present the NXFS System volume as the user's
writable file store. FAT32 volumes remain read-only. If no writable Data volume
is mounted, RAM-only file saves are volatile and do not survive a reboot.

## Keyboard, mouse, and display compatibility

The installer and installed desktop use the same kernel input event service.
The validated baseline is legacy PS/2 plus xHCI USB HID. Standard wired USB
devices and 2.4 GHz receivers that expose ordinary USB HID interfaces use the
same path; the receiver's radio protocol is not interpreted as Bluetooth.

The xHCI driver performs the firmware BIOS-to-OS ownership handoff before
taking control and supports USB low/full/high-speed plus SuperSpeed and
SuperSpeedPlus root-port link IDs. It scans the controller-advertised root-port
range (up to 255 ports), validates register offsets, and handles root-port
hotplug. USB 2 and SuperSpeed hub descriptors and class requests are supported;
the driver recursively discovers downstream devices, tracks route strings and
transaction-translator metadata, and handles hub change notifications through
interrupt-IN endpoints with bounded status-polling fallback. Hub depth, speed,
controller firmware and physical topology still require hardware validation.

Composite USB devices can expose multiple standard keyboard/mouse HID
interfaces on one xHCI slot. Each supported interface has independent endpoint,
DMA report buffer and key/button state, with bounded discovery of up to 16
interfaces. Generic HID report handling supports multiple report IDs,
16-bit relative X/Y and wheel values, horizontal scrolling, and up to 32
standard button usages. Unsupported HID classes, arbitrary vendor report
formats, proprietary gaming-mouse features, and some unusual collections are
skipped rather than being treated as universally compatible.

The PS/2 path includes extended keyboard sequences, distinct left/right
modifiers, IntelliMouse wheel/side-button packet formats, IRQ handling and a
bounded polling fallback. USB disconnect paths synthesize held-key/button
releases. xHCI controller state-loss recovery can rebuild resources after a
confirmed halt, but platform ACPI sleep/wake integration and physical
suspend/resume validation remain incomplete.

Bluetooth support is now more than USB receiver compatibility. A USB
Bluetooth HCI transport is integrated with xHCI and the Bluetooth stack:
- BLE advertising discovery and connection initiation, GATT/HOGP service and
  report-map discovery, report subscriptions, and keyboard/mouse reports routed
  into the common input queue.
- BLE Secure Connections P-256 transcript and link-encryption handling, with
  explicit six-digit Numeric Comparison approval when compatible peer IO
  capabilities allow authenticated pairing.
- Classic BR/EDR inquiry/connection and encrypted HIDP input, with Numeric
  Comparison approval for compatible MITM requests.
- An explicit compatibility Just Works path remains for peers that do not
  request MITM; that path is unauthenticated and does not protect against an
  active man-in-the-middle attacker.

Bluetooth limitations remain material: passkey entry and OOB pairing are not
implemented; persistent bonds, LTK/IRK storage and resolvable-private-address
resolution are absent; session keys are volatile and devices may need pairing
again after restart. Generic 16550 UART HCI transport code is built and
host-tested but is not automatically discovered or started by the platform.
The desktop Network Settings view owns the documented discovery/connection
and Numeric Comparison controls; Bluetooth pairing during the installer is
not a validated workflow. No physical Bluetooth adapter or radio has been
certified.

The distributable ISO QEMU workflow injects USB keyboard presses/releases and
USB mouse movement/clicks in both the installer and installed desktop, and
checks hot-unplug/reconnect behavior. Host tests cover HID parsing, composite
interface discovery, hub request/topology handling, Bluetooth HCI, GATT/HOGP,
Classic HIDP and pairing/security protocol components. These tests do not
certify physical motherboard ports, hub combinations, receivers or radios.
EHCI has partial controller and high-speed endpoint-zero control-transfer
infrastructure but does not yet enumerate and deliver HID input; OHCI/UHCI are
recognized but have no working input drivers. Use a known-good USB HID or
PS/2 device to complete installation, then use Network Settings to try a
supported USB Bluetooth adapter from the installed desktop.

The ISO and installed Limine configuration request a 1920x1080, 32-bit
framebuffer. Limine automatically selects another available mode when that
resolution is unavailable. Nexus identifies the PCI display adapter (Intel,
AMD, NVIDIA, VirtIO, VMware, or QEMU where recognized) and shows the active
display/render path in Settings. The GPU supplies scanout through the firmware
framebuffer while the Nexus CPU renderer draws the desktop; solid fills use
the CPU's REP STOSD store path, and text/rounded surfaces use fractional
coverage and alpha blending to reduce jagged edges.

This is **not yet GPU command acceleration**. Intel, AMD, NVIDIA, VirtIO GPU,
OpenGL, Vulkan, and DirectX accelerated rendering backends are not implemented.
The current desktop uses the GPU for framebuffer scanout and the CPU for
composition/drawing. A real accelerated desktop still requires a
device-specific command engine driver, GPU memory management, command
submission, synchronization, and recovery; detection alone never enables or
claims hardware rendering.

## Recovery and test coverage

Host-side tests use disposable mock block devices and inject failures at
filesystem formatting, system-payload deployment, and boot-payload deployment.
They simulate multiple restarts while preserving the disk's GPT and Recovery
journal, then verify that a retry resumes without rewriting the committed GPT.
NXFS tests unmount and remount the Data volume, verify a file, replace it with
edited contents, remount again, and verify the new generation.

The QEMU workflow additionally exercises:

- UEFI and legacy-BIOS live boot;
- full two-confirmation installation through the graphical installer on a
  disposable NVMe target, followed by a fresh UEFI reboot into the installed
  desktop and a separate legacy-BIOS boot of the same target;
- installed UEFI and BIOS boot from disposable target disks;
- graphical installation to disposable NVMe and AHCI/SATA disks;
- creation and persistence of user files across a fresh boot on both target
  types;
- a GUI text-editor insertion and save on NVMe, followed by reboot and
  verification that the larger edited file is still present;
- construction and boot-check of the install-enabled dual-mode ISO.

The simulated power cycles and QEMU reboots are not physical power-cut tests.
No physical-PC installation, controller matrix, or real-world recovery
certification has been completed.

## Current user-file manager

The installed Files view currently exposes a flat root directory with up to
64 indexed entries and eight visible entries at a time. Keyboard arrow keys
and mouse selection navigate the view. Users can create, open, edit, save, and
delete supported files. The built-in editor is limited to 4 KiB of ASCII text,
and current filenames use an 8.3-style format. This is a bounded basic file
manager, not a complete hierarchical desktop file manager.

## Known limits

- No physical hardware compatibility matrix or physical recovery tests.
- No Secure Boot support.
- No full separate userland or mature init/service manager; desktop apps and
  core services remain integrated into the kernel.
- No production-grade updates, rollback workflow, or filesystem repair
  environment beyond the implemented installer transaction recovery path.
- No claim of arbitrary GPU, audio, Wi-Fi, Bluetooth, or motherboard support.
- The browser is a bounded text-oriented client, not a full HTML5/CSS/JavaScript
  engine. Its online path uses verified TLS 1.3, a built-in CA trust bundle,
  complete HTTP response framing, redirects, and server-rendered Bing search
  results with a DuckDuckGo HTML fallback. The QEMU live-desktop acceptance
  test now performs a real HTTPS search and verifies that result links are
  parsed. Provider anti-bot challenges and modern page features can still
  prevent some sites from working.
- DNS currently supports IPv4 A queries, verified question matching, bounded
  CNAME-chain resolution, and a small positive cache with a maximum five-minute
  TTL. This is not a complete recursive resolver or full IPv6 DNS implementation.

Treat the ISO as an engineering prototype. Prefer QEMU or another disposable
test machine until physical testing has been completed.
