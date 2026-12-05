# Nexus System Monitor

## Overview

The custom desktop includes a native **System Monitor** workspace. Open it with
F6 or choose **MONITOR** from the Home workspace. The view refreshes while it is
open and reads a bounded snapshot through kernel-owned interfaces. It does not
poll raw hardware registers from the UI and does not issue storage writes.

The System Monitor is built into the Nexus kernel/desktop. It is not a Linux
application or a port of another operating system's task manager.

## Data sources

- **CPU:** CPUID vendor, brand, family/model/stepping, reported package core and
  logical-processor counts. The scheduler reports timer ticks, busy/idle ticks,
  context switches, runnable/sleeping/finished contexts, and per-context
  runtime/dispatch counts for the BSP scheduler.
- **Memory:** allocator total/free/used accounting, allocation failures, and
  DMA/DMA32/normal-zone totals and free bytes.
- **Processes:** retained native-process table entries, PID, name, state,
  exit status, staged ELF image size, measured scheduler CPU/wall-time ticks,
  and peak private user-mapped page bytes. The page-byte estimate is computed
  from the actual page-rounded ELF PT_LOAD segment ranges plus the dedicated
  user stack page allocated by the ELF loader. It excludes page-table frames
  and shared kernel mappings. CPU time is accounted in 10 ms timer-interrupt
  units for the synchronous native execution interval. It is not an
  asynchronous process scheduler's full lifetime CPU accounting.
- **Storage:** registered block-device identity/model, transport, capacity,
  logical block size and write-capability flags. Capacity is derived from the
  registered geometry; the monitor does not scan the whole disk or mount a
  filesystem as a side effect. When an NVMe controller exposes the standard
  SMART/Health log, it also reports controller temperature, available spare,
  spare threshold, percentage used, power cycles/hours, unsafe shutdowns,
  media errors, error-log entries and raw 128-bit data/command counters.
- **Network:** selected network-device name, link state, configured IPv4
  address and count of registered adapters. A missing interface is reported as
  unavailable; Wi-Fi protocol helpers do not imply that a physical WLAN radio
  driver is present.
- **Drivers and services:** PnP device count, registered/loaded drivers,
  bindings, probe failures, and running/failed/blocked service counts.
- **Display and GPU:** current display dimensions/refresh, connected monitor
  count, Virgl compositor initialization/scanout/readback status, presented
  and failed frame counters, and the last completion fence when the VirtIO-GPU
  backend exposes them.

The snapshot copies bounded lists for presentation. It marks disk, driver and
service lists as truncated when the live inventory is larger than the visible
snapshot arrays. It never assumes a list is complete merely because the visible
entries were copied.

## Accuracy boundary

The recent CPU percentage is derived from changes in measured busy/idle timer
ticks while the monitor is open. It is specifically the BSP scheduler's recent
utilization, not a whole-package multicore aggregate. The scheduler runs at
100 Hz, so readings have 10 ms granularity. Native-process CPU ticks measure
the synchronous user execution interval and exclude time when the hosting
scheduler context is switched out or waiting for an interrupt.

The monitor deliberately does **not** display invented frequency, temperature,
fan speed, battery percentage, total process page-table/kernel memory, or physical GPU
engine load. The CPU API records CPUID capabilities and nominal advertised
frequency information; it does not yet provide calibrated live clock or
thermal sensors. An unavailable data source is shown as unavailable.

NVMe health values are raw controller SMART/Health telemetry; the percentage
used field is the controller's endurance estimate and may exceed 100%. Missing
or unsupported health log pages are reported as unavailable. This does not
yet add ATA SMART support for SATA drives.

Network status refers to the selected Ethernet/IP stack interface. It does not
claim that unsupported Wi-Fi adapters work. GPU status reports the guest-side
VirtIO/Virgl state; it cannot identify whether the host's Virgl implementation
used a physical GPU or a software renderer.

## Validation

The host regression test stubs each kernel interface and verifies the data
contract, NVMe SMART log parsing, disk-capacity calculation,
scheduler/process runtime fields, loaded-driver and service-state counts,
display/GPU state, unavailable devices, and bounded/truncated inventories. The
distributable-ISO workflow compiles and runs this test with strict warnings
before it builds the ISO.
