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
    "kernel/src/render_service.c",
}
missing_sources = sorted(required_sources - source_files)
assert not missing_sources, f"gaming source files missing from release: {missing_sources}"

required_symbols = {
    "nexus_gaming_query_system",
    "nexus_gaming_assess",
    "nexus_game_library_load",
    "nexus_game_library_launch",
    "nexus_gaming_perf_report",
    "nexus_render_device_query",
    "nexus_render_resource_create",
    "nexus_render_resource_destroy",
    "nexus_render_resource_clear",
    "nexus_render_process_cleanup",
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
render_source = (ROOT / "kernel" / "src" / "render_service.c").read_text(encoding="utf-8")
render_header = (ROOT / "kernel" / "src" / "render_service.h").read_text(encoding="utf-8")
app_abi = (ROOT / "kernel" / "include" / "nexus" / "app.h").read_text(encoding="utf-8")
assert "nexus_render_process_cleanup" in render_source
assert "NEXUS_RENDER_BACKEND_VIRTIO_VIRGL" in render_header
assert "NEXUS_APP_SYS_RENDER_DEVICE_QUERY 16ULL" in app_abi
assert "NEXUS_APP_SYS_RENDER_RESOURCE_CLEAR 19ULL" in app_abi
graphics_sdk = (ROOT / "kernel" / "include" / "nexus" / "graphics2d.h").read_text(encoding="utf-8")
breakout_app = (ROOT / "sdk" / "examples" / "breakout_game.c").read_text(encoding="utf-8")
assert "nexus_gfx2d_fill_rect" in graphics_sdk
assert "nexus_gfx2d_fill_triangle" in graphics_sdk
assert "nexus_gfx2d_present" in graphics_sdk
assert '#include "nexus/graphics2d.h"' in breakout_app
assert "nexus_gfx2d_present" in breakout_app
query = gaming.split("void nexus_gaming_query_system", 1)[1].split(
    "static uint64_t graphics_api_requirements", 1
)[0]
assert "NEXUS_GAME_CAP_VULKAN" not in query
assert "NEXUS_GAME_CAP_OPENGL" not in query

print("NEXUS GAMING RELEASE INTEGRATION CHECKS PASSED")
