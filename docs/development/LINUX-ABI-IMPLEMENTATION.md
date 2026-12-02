# Linux x86-64 ABI compatibility: initial syscall entry milestone

Status: initial ring-3 Linux syscall entry and a small syscall subset are implemented. This is a compatibility foundation, not a Linux userspace runtime and not Steam/Proton support.

## What was implemented

Nexus retains its native `int 0x80` ABI and now has a separate Linux x86-64 `SYSCALL` path. Boot initialization checks the processor's SYSCALL/SYSRET feature and configures EFER.SCE, STAR, LSTAR, FMASK, and the BSP GS swap state. Each foreground process installs its kernel-stack top in the BSP syscall state before entering ring 3.

The assembly entry saves the Linux syscall register frame, switches from the user stack to that process's kernel stack through `swapgs`, dispatches to a dedicated C ABI table, restores registers, and returns through `sysretq`. Process exit records the status and returns through Nexus's existing usermode continuation. The entry is independent from the Nexus native syscall-number table.

## Supported Linux x86-64 calls in this stage

| Linux syscall | Implemented subset |
|---|---|
| `read(0)` | Existing bounded Nexus file descriptors; no stdin/terminal input descriptor |
| `pread64(17)` | Bounded read-only VFS read at an explicit offset; preserves the shared sequential file offset and returns partial chunks |
| `readv(19)`, `writev(20)` | Up to 16 vectors; reads use 4 KiB chunks and stdout/stderr writes use 128-byte chunks with partial-progress returns |
| `write(1)` | stdout/stderr only; bounded 128-byte partial writes |
| `openat(257)` | `AT_FDCWD`, root-level leaf names, `O_RDONLY`, optional `O_CLOEXEC`; `O_DIRECTORY` is supported for `.` (current directory) only. Directory-relative and nested directory opens are not implemented |
| `close(3)` | Existing per-foreground-process read-only file descriptors |
| `dup(32)`, `dup2(33)`, `dup3(292)` | Bounded descriptor duplication; aliases share the same VFS open-file description and file offset. `dup3` supports only `O_CLOEXEC`; file descriptors are limited to 3–10 |
| `fcntl(72)` | `F_GETFD`, `F_SETFD`, read-only `F_GETFL`, `F_SETFL` no-op, `F_DUPFD`, and `F_DUPFD_CLOEXEC`; duplicates share a single VFS file offset |
| `sched_yield(24)` | Yields to the existing cooperative Nexus scheduler |
| `mmap(9)` | Bounded zero-filled `MAP_PRIVATE|MAP_ANONYMOUS` mappings and eager read-only-file `MAP_PRIVATE` snapshots; optional `MAP_NORESERVE`; file offsets must be page-aligned and requested bytes must fit within the file. File contents are copied into private pages before final protection is applied. No `MAP_SHARED`, fixed placement, demand paging, page cache, or mappings past EOF |
| `mprotect(10)` | Protection changes for ranges wholly covered by tracked anonymous VM regions; W+X rejected; `PROT_NONE` removes the leaf user bit |
| `munmap(11)` | Full or partial unmap within the managed anonymous mapping aperture; holes succeed |
| `brk(12)` | Per-process page-backed heap break with a bounded growth limit |
| `arch_prctl(158)` | `ARCH_SET_FS/GET_FS` and `ARCH_SET_GS/GET_GS` for one foreground user thread; base addresses are restricted to the lower user range |
| `getrandom(318)` | Hardware-RNG-backed output when RDRAND is available; returns at most 256 bytes per call, wipes its staging buffer, and returns `EAGAIN` if the source is unavailable or fails |
| `fstat(5)` | Describes an existing read-only VFS regular-file descriptor using the x86-64 Linux stat layout |
| `lseek(8)` | Repositions an existing read-only descriptor within its file extent for `SEEK_SET`, `SEEK_CUR`, and `SEEK_END`; seeking beyond EOF is rejected |
| `nanosleep(35)` | Timer-scheduler sleep with 100 Hz granularity, rounded up to the next timer tick; no signal interruption or remaining-time reporting yet |
| `getcwd(79)` | Current VFS directory path, returned as a NUL-terminated string; path buffer is limited by the current VFS path bound |
| `access(21)` | Leaf-name existence and `R_OK` checks in the current directory; write/execute checks return `EACCES` |
| `newfstatat(262)` | `AT_FDCWD`, flags 0, regular-file leaf names only; fills the x86-64 Linux stat layout |
| `getdents64(217)` | Iterates `.`, `..`, and the current VFS directory entries through a directory descriptor; `dup` aliases share the enumeration cursor. Opening nested directories and independent per-process cwd are not supported |
| `statx(332)` | `AT_FDCWD`, flags 0, regular-file leaf names; returns type/mode/link count/UID/GID/inode/size/blocks in the 256-byte Linux layout. Time, device, mount and other unavailable metadata bits are not set |
| `getpid(39)` | Returns the currently running Nexus process ID |
| `gettid(186)` | Returns the process ID as its sole thread ID in the current single-thread-per-process model |
| `set_tid_address(218)` | Validates and stores a writable clear-child-TID pointer; writes zero on process exit. No futex wake is needed while the process has no concurrent Linux threads |
| `uname(63)` | Returns the initial Nexus x86-64 identity structure |
| `clock_gettime(228)` | `CLOCK_MONOTONIC` uses a calibrated invariant TSC when available; otherwise falls back to the 100 Hz PIT clock. Wall-clock time is not provided |
| `exit(60)`, `exit_group(231)` | Returns to the existing process runner with the requested status |

Unsupported syscall numbers return Linux `-ENOSYS`. Calls whose semantics are not implemented are not silently reported as successful.

## Native game telemetry path

This telemetry path is part of the **Nexus native ABI**, not a Linux syscall:

- Native SDK `nexus_frame_present()` (Nexus syscall ID 16) marks the end of an application's rendered frame and flushes the active VirtIO-GPU surface when that path is enabled.
- `game <ID>` arms a per-game session, associates it with the spawned process ID, and records timer interrupts only when the interrupted context was running in ring 3.
- The timer calibrates invariant TSC over PIT interrupts. When calibrated, frame-present timestamps are measured in nanoseconds. If the machine only has the 100 Hz PIT fallback, present events are counted but FPS/frame-time values are not fabricated.
- The native SDK also exposes `nexus_app_get_game_telemetry()` (Nexus syscall ID 17). While a game is running, the kernel returns a versioned snapshot only to the process whose PID owns the session. It includes present count, frame count, average FPS/frame time, and coarse CPU time/utilization where measured.
- The bundled Breakout game polls that API and displays live FPS and CPU utilization in its HUD. The shell's `gameperf` command still shows the full report after the synchronous game process exits.

GPU busy time, VRAM use, input-to-present latency, per-thread CPU accounting, and a general system-wide live overlay are **not measured or implemented yet**. The current CPU estimate comes from 100 Hz user-mode timer samples; frame timing requires calibrated invariant TSC. A process cannot query another process's active telemetry.

## Verification

The host test covers syscall-number dispatch, Linux errno results, partial writes, descriptor validation, `openat` argument restrictions, `uname` and timespec copying, PID, yielding, exit status, and unknown-syscall behavior.

The boot-time ring-3 smoke program invokes the actual x86-64 `syscall` instruction. It verifies an unknown call returns `-ENOSYS`, writes `NEXUS LINUX ABI` using Linux `write`, and exits with status 42. On success the serial log reports `NEXUS LINUX SYSCALL SMOKE TEST READY`.

## Current scope notes

`O_CLOEXEC` is recorded per descriptor, but `execve` is not implemented yet, so close-on-exec processing does not occur. The Linux file descriptor table currently has eight file slots (3–10) backed by the read-only VFS.

## Linux TCP and UDP sockets

Nexus now has a bounded IPv4 socket subset on top of its current transports. TCP supports `socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)`, blocking `connect`, `send`/`write`, `recv`/`read`, `sendto`/`recvfrom` on the connected peer, `readv`/`writev`, `dup`/`dup2`/`dup3`, `fcntl`, `fstat`, and a small `SOL_SOCKET` getsockopt set. UDP supports `socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP)`, `bind` to wildcard or the local IPv4 address, ephemeral ports, UDP `connect`, `send`/`sendto`, `recv`/`recvfrom`, and one-datagram `readv`/`writev`. Descriptors occupy 11–18 and are reclaimed when their owning process exits. Only one TCP connection can be active because the TCP transport is currently global and synchronous. The UDP receive side uses an eight-datagram FIFO (up to 1400 bytes per datagram), keyed by local destination port; a full queue drops the newest datagram.

This is not a complete Linux socket API. IPv6, AF_UNIX, TCP `listen`/`accept`, nonblocking sockets, poll/epoll, sendmsg/recvmsg, shutdown, socketpair, multicast/broadcast, multiple concurrent TCP connections, UDP checksum validation, and full socket option semantics are unsupported. UDP receives block for a bounded timeout; only a small fixed number of datagrams may be queued. The Linux ABI host test checks dispatcher routing; the socket module has a separate transport-mocked test.

## Not implemented yet

This does **not** run the Steam client, glibc, musl, a general Linux binary, Wine, or Proton. Important missing work includes:

- shared mappings, fixed placement, demand paging, page cache, copy-on-write, guard pages, signal-based `SIGBUS` for file mappings beyond EOF, and complete VMA semantics. File-backed private maps are eager snapshots only; the mapped bytes no longer track later file changes;
- the full dynamically linked ELF loader, dependency resolution, symbol lookup, relocations, TLS, constructors, RELRO, and shared-library ABI;
- Linux thread/process operations such as `clone`, concurrent thread lifecycle, futex wait/wake, signals, robust-list processing, and independent per-process file descriptor tables. `gettid` and `set_tid_address` are implemented only for the current one-thread process model; the current `arch_prctl` FS/GS support is only the single-thread TLS base primitive and does not provide Linux thread creation or scheduling;
- complete file semantics, directories, metadata/stat, pipes, sockets, poll/epoll, device files, `/proc`, `/sys`, and `/dev`;
- the remaining Linux syscall surface required by the chosen C runtime and Steam Runtime;
- OpenGL/Vulkan userspace APIs, complete GPU command/VM management, modern audio mixing/HDA, and the windowing/display contract required by Proton games.

In particular, file-backed/shared `mmap`, `clone`, futexes, signals, Linux thread setup beyond the single-thread FS/GS base primitive, dynamic linking, and most of the remaining Linux syscall surface still return `ENOSYS` or are deliberately unsupported. These are required by a conventional Linux runtime.

## Next acceptance milestones

1. Extend the anonymous VM subset to file-backed/shared mappings, demand paging, page-fault handling, VMA merging/splitting, and robust per-process address-space ownership.
2. Implement the dynamic ELF interpreter and shared-library ABI, with symbol resolution, the required x86-64 relocation set, TLS modules, constructors, RELRO, and negative/security tests.
3. Add per-process file descriptors, `clone`/thread lifecycle, futexes, TLS/arch-prctl, signals, and wait/reap semantics.
4. Build a minimal Linux userspace runtime and test core shell/utility binaries before attempting Steam Runtime.
5. Complete a real 3D device path and Vulkan/OpenGL APIs; wire audio, controller, filesystem, and compositor integration; only then begin Wine/Proton/Steam client work.

The immediate objective is a boot-tested Linux ABI vertical slice that does not destabilize the native Nexus ABI. A launcher or Store listing is not compatibility evidence.
