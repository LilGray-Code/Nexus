#include "gaming.h"
#include "ac97.h"
#include "cpu.h"
#include "gpu.h"
#include "graphics.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

static bool audio_ready;
static uint64_t cpu_features;
static uint64_t display_width;
static uint64_t display_height;
static struct nexus_gpu_info primary_gpu;

bool ac97_is_ready(void) { return audio_ready; }
bool nexus_cpu_has_feature(uint64_t feature) {
    return (cpu_features & feature) == feature;
}
uint64_t graphics_width(void) { return display_width; }
uint64_t graphics_height(void) { return display_height; }
const struct nexus_gpu_info *gpu_primary_info(void) {
    return primary_gpu.present ? &primary_gpu : NULL;
}

static void reset_fakes(void) {
    audio_ready = false;
    cpu_features = 0U;
    display_width = 0U;
    display_height = 0U;
    primary_gpu = (struct nexus_gpu_info){0};
}

static void test_capabilities_report_only_implemented_interfaces(void) {
    reset_fakes();
    struct nexus_gaming_system_capabilities system;
    nexus_gaming_query_system(&system);
    assert((system.available & NEXUS_GAME_CAP_NATIVE_STATIC_ELF) != 0U);
    assert((system.available & NEXUS_GAME_CAP_USB_HID_GAMEPAD) != 0U);
    assert((system.available & NEXUS_GAME_CAP_DISPLAY_2D) == 0U);
    assert((system.available & NEXUS_GAME_CAP_AUDIO_AC97_PCM) == 0U);
    assert((system.available & NEXUS_GAME_CAP_LINUX_SYSCALL_ABI) == 0U);
    assert((system.available & NEXUS_GAME_CAP_DYNAMIC_ELF_LINKING) == 0U);
    assert((system.available & NEXUS_GAME_CAP_STEAM_CLIENT) == 0U);
    assert((system.available & NEXUS_GAME_CAP_PROTON_RUNTIME) == 0U);
    assert((system.available & NEXUS_GAME_CAP_VULKAN) == 0U);
    assert((system.available & NEXUS_GAME_CAP_OPENGL) == 0U);
    assert((system.available & NEXUS_GAME_CAP_GPU_3D_RENDERING) == 0U);

    display_width = 1920U;
    display_height = 1080U;
    audio_ready = true;
    cpu_features = NEXUS_CPU_FEATURE_SSE3;
    primary_gpu = (struct nexus_gpu_info){
        .present = true, .vendor_id = 0x1234U, .device_id = 0x5678U,
        .hardware_2d_acceleration = false,
        .hardware_3d_acceleration = false
    };
    nexus_gaming_query_system(&system);
    assert((system.available & NEXUS_GAME_CAP_DISPLAY_2D) != 0U);
    assert((system.available & NEXUS_GAME_CAP_AUDIO_AC97_PCM) != 0U);
    assert((system.available & NEXUS_GAME_CAP_CPU_SSE3) != 0U);
    assert(system.gpu_vendor_id == 0x1234U);
    assert(system.gpu_device_id == 0x5678U);
    assert((system.available & NEXUS_GAME_CAP_GPU_3D_RENDERING) == 0U);
}

static void test_platform_and_graphics_requirements(void) {
    const uint64_t steam = nexus_gaming_platform_requirements(
        NEXUS_GAME_PLATFORM_STEAM_LINUX, NEXUS_GAME_GRAPHICS_OPENGL);
    assert((steam & NEXUS_GAME_CAP_GLIBC_32) != 0U);
    assert((steam & NEXUS_GAME_CAP_GLIBC_64) != 0U);
    assert((steam & NEXUS_GAME_CAP_DYNAMIC_ELF_LINKING) != 0U);
    assert((steam & NEXUS_GAME_CAP_DBUS_SESSION) != 0U);
    assert((steam & NEXUS_GAME_CAP_X11_WSI) != 0U);
    assert((steam & NEXUS_GAME_CAP_AUDIO_SERVER) != 0U);

    const uint64_t dx11 = nexus_gaming_platform_requirements(
        NEXUS_GAME_PLATFORM_PROTON, NEXUS_GAME_GRAPHICS_DIRECT3D_11);
    assert((dx11 & NEXUS_GAME_CAP_DXVK) != 0U);
    assert((dx11 & NEXUS_GAME_CAP_VULKAN_1_4) != 0U);
    assert((dx11 & NEXUS_GAME_CAP_GPU_3D_RENDERING) != 0U);

    const uint64_t dx12 = nexus_gaming_platform_requirements(
        NEXUS_GAME_PLATFORM_PROTON, NEXUS_GAME_GRAPHICS_DIRECT3D_12);
    assert((dx12 & NEXUS_GAME_CAP_VKD3D_PROTON) != 0U);
    assert((dx12 & NEXUS_GAME_CAP_VULKAN_1_3) != 0U);

    assert(nexus_gaming_platform_requirements(
        NEXUS_GAME_PLATFORM_NATIVE_NEXUS,
        NEXUS_GAME_GRAPHICS_DIRECT3D_11) == UINT64_MAX);
    assert(nexus_gaming_platform_requirements(
        NEXUS_GAME_PLATFORM_STEAM_LINUX,
        NEXUS_GAME_GRAPHICS_DIRECT3D_12) == UINT64_MAX);
}

static void test_assessment_is_tied_to_real_prerequisites_and_hardware(void) {
    struct nexus_game_descriptor game = {
        .platform = NEXUS_GAME_PLATFORM_NATIVE_NEXUS,
        .graphics_api = NEXUS_GAME_GRAPHICS_NONE,
        .anticheat = NEXUS_GAME_ANTICHEAT_NONE,
        .compatibility = NEXUS_GAME_COMPAT_UNTESTED,
        .additional_required_capabilities = NEXUS_GAME_CAP_DISPLAY_2D
    };
    struct nexus_gaming_system_capabilities system = {
        .available = NEXUS_GAME_CAP_NATIVE_STATIC_ELF |
                     NEXUS_GAME_CAP_DISPLAY_2D,
        .gpu_vendor_id = 0x1234U,
        .gpu_device_id = 0x5678U,
        .gpu_driver_version = 2U
    };
    struct nexus_game_assessment assessment;
    assert(nexus_gaming_assess(&game, &system, &assessment));
    assert(assessment.status == NEXUS_GAME_ASSESS_READY_TO_TEST);

    game.compatibility = NEXUS_GAME_COMPAT_VERIFIED;
    game.tested_capabilities = assessment.required_capabilities;
    game.tested_gpu_vendor_id = 0x1234U;
    game.tested_gpu_device_id = 0x5678U;
    game.tested_gpu_driver_version = 2U;
    assert(nexus_gaming_assess(&game, &system, &assessment));
    assert(assessment.status == NEXUS_GAME_ASSESS_VERIFIED);

    system.gpu_driver_version = 3U;
    assert(nexus_gaming_assess(&game, &system, &assessment));
    assert(assessment.status == NEXUS_GAME_ASSESS_NEEDS_RETEST);

    game.compatibility = NEXUS_GAME_COMPAT_UNTESTED;
    game.platform = NEXUS_GAME_PLATFORM_STEAM_LINUX;
    game.graphics_api = NEXUS_GAME_GRAPHICS_OPENGL;
    assert(nexus_gaming_assess(&game, &system, &assessment));
    assert(assessment.status == NEXUS_GAME_ASSESS_MISSING_PREREQUISITES);
    assert((assessment.missing_capabilities & NEXUS_GAME_CAP_GLIBC_32) != 0U);
    assert((assessment.missing_capabilities & NEXUS_GAME_CAP_X11_WSI) != 0U);
}

static void test_unknown_and_kernel_anticheat_fail_closed(void) {
    struct nexus_game_descriptor game = {
        .platform = NEXUS_GAME_PLATFORM_PROTON,
        .graphics_api = NEXUS_GAME_GRAPHICS_DIRECT3D_11,
        .anticheat = NEXUS_GAME_ANTICHEAT_KERNEL,
        .compatibility = NEXUS_GAME_COMPAT_UNTESTED
    };
    struct nexus_gaming_system_capabilities system = {0};
    struct nexus_game_assessment assessment;
    assert(nexus_gaming_assess(&game, &system, &assessment));
    assert(assessment.status == NEXUS_GAME_ASSESS_BLOCKED_ANTICHEAT);
    game.anticheat = NEXUS_GAME_ANTICHEAT_UNKNOWN;
    assert(nexus_gaming_assess(&game, &system, &assessment));
    assert(assessment.status == NEXUS_GAME_ASSESS_BLOCKED_ANTICHEAT);
}

int main(void) {
    test_capabilities_report_only_implemented_interfaces();
    test_platform_and_graphics_requirements();
    test_assessment_is_tied_to_real_prerequisites_and_hardware();
    test_unknown_and_kernel_anticheat_fail_closed();
    puts("NEXUS GAMING CAPABILITY TESTS PASSED");
    return 0;
}
