#!/usr/bin/env python3
"""Release integration guard for the Nexus gaming expansion."""
from __future__ import annotations

import runpy
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
release = runpy.run_path(str(ROOT / "build" / "release.py"))

source_files = {
    path
    for _, group in release["SOURCE_GROUPS"]
    for path in group
}
required_sources = {
    "kernel/src/gaming.c",
    "kernel/src/game_library.c",
    "kernel/src/gaming_perf.c",
    "kernel/src/gaming_runtime.c",
}
missing_sources = sorted(required_sources - source_files)
assert not missing_sources, f"gaming source files missing from release: {missing_sources}"

required_symbols = {
    "nexus_gaming_query_system",
    "nexus_gaming_assess",
    "nexus_game_library_load",
    "nexus_game_library_launch",
    "nexus_gaming_perf_report",
    "nexus_gaming_runtime_arm",
    "nexus_gaming_runtime_record_present",
    "nexus_gaming_runtime_get_last_report",
    "usermode_sys_frame_present",
    "timer_monotonic_ns",
}
missing_symbols = sorted(required_symbols - release["REQUIRED_KERNEL_SYMBOLS"])
assert not missing_symbols, f"gaming symbols missing from release checks: {missing_symbols}"

assert "ARCADE.ELF" in release["REQUIRED_PACK_ENTRIES"], (
    "bundled native Breakout game is missing from the system pack contract"
)

desktop = (ROOT / "kernel" / "src" / "desktop.c").read_text(encoding="utf-8")
library = (ROOT / "kernel" / "src" / "game_library.c").read_text(encoding="utf-8")
gaming = (ROOT / "kernel" / "src" / "gaming.c").read_text(encoding="utf-8")
assert "NEXUS_BREAKOUT" in desktop and "ARCADE.ELF" in desktop
assert "nexus_game_library_launch" in desktop
assert "GAMES.NXL" in library
query = gaming.split("void nexus_gaming_query_system", 1)[1].split(
    "static uint64_t graphics_api_requirements", 1
)[0]
assert "NEXUS_GAME_CAP_VULKAN" not in query
assert "NEXUS_GAME_CAP_OPENGL" not in query

# Verify that the bundled Breakout app drives the native frame telemetry path.
app_header = (ROOT / "kernel" / "include" / "nexus" / "app.h").read_text(encoding="utf-8")
breakout_source = (ROOT / "sdk" / "examples" / "breakout_game.c").read_text(encoding="utf-8")
sdk_makefile = (ROOT / "sdk" / "Makefile").read_text(encoding="utf-8")
iso_builder = (ROOT / "build" / "build-iso.sh").read_text(encoding="utf-8")
assert "NEXUS_APP_SYS_FRAME_PRESENT 16ULL" in app_header
assert "nexus_app_frame_present(void)" in app_header
assert "nexus_app_frame_present()" in breakout_source
assert "NEXUS_APP_SYS_GAME_PERF_QUERY 17ULL" in app_header
assert "nexus_app_get_game_telemetry(" in app_header
assert "struct nexus_app_game_telemetry *telemetry" in app_header
assert "nexus_app_get_game_telemetry(&telemetry)" in breakout_source
assert "live_fps" in breakout_source and "live_cpu_percent" in breakout_source
assert "nexus_gaming_runtime_get_live_report" in (ROOT / "kernel" / "src" / "gaming_runtime.c").read_text(encoding="utf-8")
assert "usermode_sys_game_perf_query" in (ROOT / "kernel" / "src" / "interrupts.c").read_text(encoding="utf-8")
assert "$(ARCADE_APP)" in sdk_makefile
assert "sdk/build/breakout_game.elf" in iso_builder

print("NEXUS GAMING RELEASE INTEGRATION CHECKS PASSED")
