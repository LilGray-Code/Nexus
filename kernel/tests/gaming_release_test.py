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
    "kernel/src/audio_mixer.c",
}
missing_sources = sorted(required_sources - source_files)
assert not missing_sources, f"gaming source files missing from release: {missing_sources}"

required_symbols = {
    "nexus_gaming_query_system",
    "nexus_gaming_assess",
    "nexus_game_library_load",
    "nexus_game_library_launch",
    "nexus_gaming_perf_report",
    "nexus_audio_mix_s16_stereo",
    "ac97_write_pcm_mixed_s16_stereo_48k",
    "usermode_sys_audio_mix_write",
    "virtio_gpu_3d_readback_rgba8",
    "virtio_gpu_3d_resource_upload",
    "virtio_gpu_3d_draw_mesh_tgsi_rgba32",
    "virtio_gpu_3d_draw_indexed_mesh_tgsi_rgba32",
    "virtio_gpu_3d_draw_triangle_rgba32",
    "virtio_gpu_3d_draw_triangles_rgba32",
    "nexus_virgl_encode_triangle_rgba32",
    "nexus_virgl_encode_triangles_rgba32",
    "nexus_virgl_encode_triangles_tgsi_rgba32",
    "nexus_virgl_encode_triangles_tgsi_layout_rgba32",
    "nexus_virgl_encode_indexed_triangles_tgsi_layout_rgba32",
    "nexus_virgl_encode_triangle_red",
}
missing_symbols = sorted(required_symbols - release["REQUIRED_KERNEL_SYMBOLS"])
assert not missing_symbols, f"gaming symbols missing from release checks: {missing_symbols}"

assert "ARCADE.ELF" in release["REQUIRED_PACK_ENTRIES"], (
    "bundled native Breakout game is missing from the system pack contract"
)

assert "AUDIO_MIX.ELF" in release["REQUIRED_PACK_ENTRIES"], (
    "bundled multi-source audio demo is missing from the system pack contract"
)
build_script = (ROOT / "build" / "build-iso.sh").read_text(encoding="utf-8")
assert "--file AUDIO_MIX.ELF=sdk/build/audio_mix_demo.elf" in build_script
mixer_header = (ROOT / "kernel" / "src" / "audio_mixer.h").read_text(encoding="utf-8")
assert "NEXUS_AUDIO_MIX_MAX_STREAMS 8U" in mixer_header
usermode = (ROOT / "kernel" / "src" / "usermode.c").read_text(encoding="utf-8")
interrupts = (ROOT / "kernel" / "src" / "interrupts.c").read_text(encoding="utf-8")
app_header = (ROOT / "kernel" / "include" / "nexus" / "app.h").read_text(encoding="utf-8")
assert "usermode_sys_audio_mix_write" in usermode
assert "case NEXUS_SYS_AUDIO_MIX_WRITE" in interrupts
assert "usermode_sys_audio_mix_write(" in interrupts
assert "nexus_app_audio_mix_write_48k_s16_stereo" in app_header
assert "AUDIO_MIX_APP" in (ROOT / "sdk" / "Makefile").read_text(encoding="utf-8")

gpu = (ROOT / "kernel" / "src" / "virtio_gpu.c").read_text(encoding="utf-8")
gpu_header = (ROOT / "kernel" / "src" / "virtio_gpu.h").read_text(encoding="utf-8")
assert "VIRTIO_GPU_CMD_TRANSFER_FROM_HOST_3D" in gpu
assert "virtio_gpu_3d_readback_rgba8" in gpu
assert "virtio_gpu_3d_resource_upload" in gpu
assert "virtio_gpu_3d_draw_triangle_rgba32" in gpu
assert "virtio_gpu_3d_draw_triangles_rgba32" in gpu
assert "nexus_virgl_encode_triangles_rgba32" in (ROOT / "kernel" / "src" / "virgl_protocol.c").read_text(encoding="utf-8")
assert "nexus_virgl_encode_triangles_tgsi_rgba32" in (ROOT / "kernel" / "src" / "virgl_protocol.c").read_text(encoding="utf-8")
assert "nexus_virgl_encode_triangle_rgba32" in (ROOT / "kernel" / "src" / "virgl_protocol.c").read_text(encoding="utf-8")
assert "render_readback_verified" in gpu_header
assert "gpu_virgl_triangle_readback_test" in gpu
assert "virtio_gpu_3d_draw_mesh_tgsi_rgba32" in gpu
assert "virtio_gpu_3d_draw_indexed_mesh_tgsi_rgba32" in gpu
assert "nexus_virgl_encode_indexed_triangles_tgsi_layout_rgba32" in (ROOT / "kernel" / "src" / "virgl_protocol.c").read_text(encoding="utf-8")
assert "nexus_virgl_encode_triangles_tgsi_layout_rgba32" in (ROOT / "kernel" / "src" / "virgl_protocol.c").read_text(encoding="utf-8")
assert "nexus_virgl_encode_triangle_red" in (ROOT / "kernel" / "src" / "virgl_protocol.c").read_text(encoding="utf-8")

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

print("NEXUS GAMING RELEASE INTEGRATION CHECKS PASSED")
