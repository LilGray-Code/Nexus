# Linux x86-64 ABI compatibility: initial syscall entry milestone

Status: initial ring-3 Linux syscall entry and a small syscall subset are implemented. This is a compatibility foundation, not a Linux userspace runtime and not Steam/Proton support.

## What was implemented

Nexus retains its native `int 0x80` ABI and now has a separate Linux x86-64 `SYSCALL` path. Boot initialization checks the processor's SYSCALL/SYSRET feature and configures EFER.SCE, STAR, LSTAR, FMASK, and the BSP GS swap state. Each foreground process installs its kernel-stack top in the BSP syscall state before entering ring 3.

The assembly entry saves the Linux syscall register frame, switches from the user stack to that process's kernel stack through `swapgs`, dispatches to a dedicated C ABI table, restores registers, and returns through `sysretq`. Process exit records the status and returns through Nexus's existing usermode continuation. The entry is independent from the Nexus native syscall-number table.

## Supported Linux x86-64 calls in this stage

| Linux syscall | Implemented subset |
|---|---|
| `read(0)` | Existing bounded Nexus file descriptors; no stdin/terminal input descriptor |
| `write(1)` | stdout/stderr only; bounded 128-byte partial writes |
| `openat(257)` | `AT_FDCWD`, root-level leaf names, `O_RDONLY`, mode zero |
| `close(3)` | Existing per-foreground-process read-only file descriptors |
| `sched_yield(24)` | Yields to the existing cooperative Nexus scheduler |
| `mmap(9)` | Bounded, zero-filled `MAP_PRIVATE|MAP_ANONYMOUS` mappings; optional `MAP_NORESERVE`; user-range hints, no file-backed mappings or fixed placement |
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
| `getpid(39)` | Returns the currently running Nexus process ID |
| `uname(63)` | Returns the initial Nexus x86-64 identity structure |
| `clock_gettime(228)` | `CLOCK_MONOTONIC` using the current 100 Hz timer; wall-clock time is not provided |
| `exit(60)`, `exit_group(231)` | Returns to the existing process runner with the requested status |

Unsupported syscall numbers return Linux `-ENOSYS`. Calls whose semantics are not implemented are not silently reported as successful.

## Verification

The host test covers syscall-number dispatch, Linux errno results, partial writes, descriptor validation, `openat` argument restrictions, `uname` and timespec copying, PID, yielding, exit status, and unknown-syscall behavior.

The boot-time ring-3 smoke program invokes the actual x86-64 `syscall` instruction. It verifies an unknown call returns `-ENOSYS`, writes `NEXUS LINUX ABI` using Linux `write`, and exits with status 42. On success the serial log reports `NEXUS LINUX SYSCALL SMOKE TEST READY`.

## Not implemented yet

This does **not** run the Steam client, glibc, musl, a general Linux binary, Wine, or Proton. Important missing work includes:

- file-backed/shared mappings, fixed mappings, demand paging, copy-on-write, guard pages, general VMA merging/splitting semantics, and complete per-process virtual-memory management beyond the managed anonymous aperture;
- the full dynamically linked ELF loader, dependency resolution, symbol lookup, relocations, TLS, constructors, RELRO, and shared-library ABI;
- Linux thread/process operations such as `clone`, futexes, signals, robust lists, and independent per-process file descriptor tables. The current `arch_prctl` FS/GS support is only the single-thread TLS base primitive; it does not provide Linux thread creation or scheduling;
- complete file semantics, directories, metadata/stat, pipes, sockets, poll/epoll, device files, `/proc`, `/sys`, and `/dev`;
- the remaining Linux syscall surface required by the chosen C runtime and Steam Runtime;
- OpenGL/Vulkan userspace APIs, complete GPU command/VM management, modern audio mixing/HDA, and the windowing/display contract required by Proton games.

In particular, `mmap`, `brk`, `futex`, `arch_prctl`, and Linux thread setup calls still return `ENOSYS`. These are not optional for a conventional Linux runtime.

## Next acceptance milestones

1. Add page-backed virtual memory areas and safe Linux `mmap`/`munmap`/`mprotect`/`brk` behavior, including page-fault handling and per-process address-space ownership.
2. Implement the dynamic ELF loader and shared-library ABI, with symbol resolution, the required x86-64 relocation set, TLS, constructors, and negative/security tests.
3. Add per-process file descriptors, `clone`/thread lifecycle, futexes, TLS/arch-prctl, signals, and wait/reap semantics.
4. Build a minimal Linux userspace runtime and test core shell/utility binaries before attempting Steam Runtime.
5. Complete a real 3D device path and Vulkan/OpenGL APIs; wire audio, controller, filesystem, and compositor integration; only then begin Wine/Proton/Steam client work.

The immediate objective is a boot-tested Linux ABI vertical slice that does not destabilize the native Nexus ABI. A launcher or Store listing is not compatibility evidence.
