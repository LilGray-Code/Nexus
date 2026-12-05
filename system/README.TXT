NEXUS OS - BUNDLED SYSTEM APPLICATIONS

This system pack is installed on the EFI System Partition and loaded at boot.
Its files are immutable system resources. User-created files are stored on the
separate Nexus Data volume when it is available.

Open the Files application to see the bundled native ELF programs. Select an
ELF file and choose Run ELF (or use Ctrl+Enter) to launch it.

Included examples:
  KINETIC.ELF  - framebuffer drawing, timer and keyboard/mouse input
  GAMEPAD.ELF  - generic USB HID gamepad status and axis display
  AUDIO.ELF    - bounded AC'97 PCM playback demonstration
  PIE.ELF      - static PIE and relative relocation example

These are Nexus-native SDK examples, not Windows programs, Steam titles,
or general Linux applications. Hardware-dependent examples may report that
their optional device is unavailable on a particular computer.

The system pack is read-only. Copy files to the Nexus Data volume before
editing them. The installer preserves the system pack on the EFI partition.


Additional ISO resource:
  OFFLINE-KIT.TAR.GZ - offline source and recovery reference bundle. It
  includes the custom kernel and installer source, native SDK headers and
  examples, source tests, boot configuration, build scripts, hardware/input
  compatibility matrices, architecture notes, and recovery instructions.
  Its members are indexed by a SHA-256 manifest. It can be extracted on
  another computer without a network connection and is separate from the
  boot-time system pack, so the archive is not loaded into kernel memory.
