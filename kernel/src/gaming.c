#include "gaming.h"

#include "ac97.h"
#include "cpu.h"
#include "gpu.h"
#include "graphics.h"

#include <stddef.h>
#include <stdint.h>

void nexus_gaming_query_system(
    struct nexus_gaming_system_capabilities *capabilities) {
    if (capabilities == NULL) return;
    *capabilities = (struct nexus_gaming_system_capabilities){0};

    /* Native applications currently use the bounded static ELF ABI. */
    capabilities->available |= NEXUS_GAME_CAP_NATIVE_STATIC_ELF;
    /* Standard USB HID gamepad decoding and the app polling ABI exist. */
    capabilities->available |= NEXUS_GAME_CAP_USB_HID_GAMEPAD;

    if (graphics_width() != 0U && graphics_height() != 0U)
        capabilities->available |= NEXUS_GAME_CAP_DISPLAY_2D;
    if (ac97_is_ready())
        capabilities->available |= NEXUS_GAME_CAP_AUDIO_AC97_PCM;
    if (nexus_cpu_has_feature(NEXUS_CPU_FEATURE_SSE3))
        capabilities->available |= NEXUS_GAME_CAP_CPU_SSE3;

    const struct nexus_gpu_info *primary = gpu_primary_info();
    if (primary != NULL) {
        capabilities->gpu_vendor_id = primary->vendor_id;
        capabilities->gpu_device_id = primary->device_id;
        /*
         * The current GPU inventory initializes acceleration flags to
         * false. Only a future driver that changes those runtime flags after
         * successful initialization can make these capabilities available.
         */
        if (primary->hardware_2d_acceleration)
            capabilities->available |= NEXUS_GAME_CAP_GPU_2D_RENDERING;
        if (primary->hardware_3d_acceleration)
            capabilities->available |= NEXUS_GAME_CAP_GPU_3D_RENDERING;
    }

    /*
     * Linux/Win32 APIs, glibc, dynamic linking, Steam, Wine/Proton, OpenGL,
     * Vulkan, DXVK, VKD3D, GPU fences, and hardware video decode stay clear
     * until their actual runtime and driver implementations are integrated.
     * Merely enumerating an Intel/AMD/NVIDIA/VirtIO PCI device is insufficient.
     */
}

static uint64_t graphics_api_requirements(
    enum nexus_game_graphics_api graphics_api) {
    switch (graphics_api) {
        case NEXUS_GAME_GRAPHICS_NONE:
            return 0U;
        case NEXUS_GAME_GRAPHICS_OPENGL:
            return NEXUS_GAME_CAP_OPENGL;
        case NEXUS_GAME_GRAPHICS_VULKAN:
            return NEXUS_GAME_CAP_VULKAN;
        case NEXUS_GAME_GRAPHICS_DIRECT3D_8_9:
        case NEXUS_GAME_GRAPHICS_DIRECT3D_10:
        case NEXUS_GAME_GRAPHICS_DIRECT3D_11:
            return NEXUS_GAME_CAP_DXVK | NEXUS_GAME_CAP_VULKAN |
                   NEXUS_GAME_CAP_VULKAN_1_4 |
                   NEXUS_GAME_CAP_GPU_3D_RENDERING;
        case NEXUS_GAME_GRAPHICS_DIRECT3D_12:
            return NEXUS_GAME_CAP_VKD3D_PROTON |
                   NEXUS_GAME_CAP_VULKAN |
                   NEXUS_GAME_CAP_VULKAN_1_3 |
                   NEXUS_GAME_CAP_GPU_3D_RENDERING;
        default:
            return UINT64_MAX;
    }
}

uint64_t nexus_gaming_platform_requirements(
    enum nexus_game_platform platform,
    enum nexus_game_graphics_api graphics_api) {
    const uint64_t steam_requirements =
        NEXUS_GAME_CAP_LINUX_SYSCALL_ABI |
        NEXUS_GAME_CAP_POSIX_RUNTIME |
        NEXUS_GAME_CAP_GLIBC_32 |
        NEXUS_GAME_CAP_GLIBC_64 |
        NEXUS_GAME_CAP_DYNAMIC_ELF_LINKING |
        NEXUS_GAME_CAP_MULTILIB_GRAPHICS |
        NEXUS_GAME_CAP_DBUS_SESSION |
        NEXUS_GAME_CAP_X11_WSI |
        NEXUS_GAME_CAP_AUDIO_SERVER |
        NEXUS_GAME_CAP_NETWORK_SOCKETS |
        NEXUS_GAME_CAP_STEAM_RUNTIME |
        NEXUS_GAME_CAP_STEAM_CLIENT |
        NEXUS_GAME_CAP_CPU_CMPXCHG16B |
        NEXUS_GAME_CAP_CPU_SSE3;
    const uint64_t graphics = graphics_api_requirements(graphics_api);
    if (graphics == UINT64_MAX) return UINT64_MAX;

    switch (platform) {
        case NEXUS_GAME_PLATFORM_NATIVE_NEXUS:
            if (graphics_api >= NEXUS_GAME_GRAPHICS_DIRECT3D_8_9)
                return UINT64_MAX;
            return NEXUS_GAME_CAP_NATIVE_STATIC_ELF | graphics;
        case NEXUS_GAME_PLATFORM_STEAM_LINUX:
            if (graphics_api >= NEXUS_GAME_GRAPHICS_DIRECT3D_8_9)
                return UINT64_MAX;
            return steam_requirements | NEXUS_GAME_CAP_OPENGL | graphics;
        case NEXUS_GAME_PLATFORM_PROTON:
            return steam_requirements |
                   NEXUS_GAME_CAP_OPENGL |
                   NEXUS_GAME_CAP_WINE_RUNTIME |
                   NEXUS_GAME_CAP_PROTON_RUNTIME |
                   NEXUS_GAME_CAP_VULKAN |
                   NEXUS_GAME_CAP_GPU_3D_RENDERING |
                   NEXUS_GAME_CAP_GPU_FENCE_SYNC | graphics;
        case NEXUS_GAME_PLATFORM_WINE:
            return NEXUS_GAME_CAP_LINUX_SYSCALL_ABI |
                   NEXUS_GAME_CAP_POSIX_RUNTIME |
                   NEXUS_GAME_CAP_GLIBC_64 |
                   NEXUS_GAME_CAP_DYNAMIC_ELF_LINKING |
                   NEXUS_GAME_CAP_WINE_RUNTIME | graphics;
        default:
            return UINT64_MAX;
    }
}

static uint64_t anticheat_requirements(
    enum nexus_game_anticheat anticheat,
    enum nexus_game_platform platform) {
    switch (anticheat) {
        case NEXUS_GAME_ANTICHEAT_NONE:
            return 0U;
        case NEXUS_GAME_ANTICHEAT_EASY:
            return platform == NEXUS_GAME_PLATFORM_PROTON
                ? NEXUS_GAME_CAP_EASY_ANTICHEAT_PROTON
                : NEXUS_GAME_CAP_USERSPACE_ANTICHEAT;
        case NEXUS_GAME_ANTICHEAT_BATTLEYE:
            return platform == NEXUS_GAME_PLATFORM_PROTON
                ? NEXUS_GAME_CAP_BATTLEYE_PROTON
                : NEXUS_GAME_CAP_USERSPACE_ANTICHEAT;
        case NEXUS_GAME_ANTICHEAT_USERSPACE_OTHER:
            return NEXUS_GAME_CAP_USERSPACE_ANTICHEAT;
        case NEXUS_GAME_ANTICHEAT_KERNEL:
            return NEXUS_GAME_CAP_KERNEL_ANTICHEAT;
        case NEXUS_GAME_ANTICHEAT_UNKNOWN:
        default:
            return UINT64_MAX;
    }
}

bool nexus_gaming_assess(
    const struct nexus_game_descriptor *game,
    const struct nexus_gaming_system_capabilities *system,
    struct nexus_game_assessment *assessment) {
    if (assessment == NULL) return false;
    *assessment = (struct nexus_game_assessment){
        .status = NEXUS_GAME_ASSESS_INVALID
    };
    if (game == NULL || system == NULL ||
        game->platform < NEXUS_GAME_PLATFORM_NATIVE_NEXUS ||
        game->platform > NEXUS_GAME_PLATFORM_WINE ||
        game->graphics_api > NEXUS_GAME_GRAPHICS_DIRECT3D_12 ||
        game->anticheat > NEXUS_GAME_ANTICHEAT_UNKNOWN ||
        game->compatibility > NEXUS_GAME_COMPAT_UNSUPPORTED)
        return false;

    uint64_t required = nexus_gaming_platform_requirements(
        game->platform, game->graphics_api);
    const uint64_t anti_cheat =
        anticheat_requirements(game->anticheat, game->platform);
    if (required == UINT64_MAX) {
        assessment->status = NEXUS_GAME_ASSESS_INVALID;
        return true;
    }
    if (anti_cheat == UINT64_MAX ||
        (anti_cheat != 0U && (anti_cheat & ~system->available) != 0U)) {
        assessment->status = NEXUS_GAME_ASSESS_BLOCKED_ANTICHEAT;
        return true;
    }
    required |= game->additional_required_capabilities | anti_cheat;
    assessment->required_capabilities = required;

    if (game->compatibility == NEXUS_GAME_COMPAT_UNSUPPORTED) {
        assessment->status = NEXUS_GAME_ASSESS_TESTED_UNSUPPORTED;
        return true;
    }

    assessment->missing_capabilities = required & ~system->available;
    if (assessment->missing_capabilities != 0U) {
        assessment->status = NEXUS_GAME_ASSESS_MISSING_PREREQUISITES;
        return true;
    }

    if (game->compatibility == NEXUS_GAME_COMPAT_UNTESTED) {
        assessment->status = NEXUS_GAME_ASSESS_READY_TO_TEST;
        return true;
    }

    if ((game->tested_capabilities & required) != required ||
        game->tested_gpu_vendor_id != system->gpu_vendor_id ||
        game->tested_gpu_device_id != system->gpu_device_id ||
        game->tested_gpu_driver_version != system->gpu_driver_version) {
        assessment->status = NEXUS_GAME_ASSESS_NEEDS_RETEST;
        return true;
    }

    assessment->status =
        game->compatibility == NEXUS_GAME_COMPAT_VERIFIED
            ? NEXUS_GAME_ASSESS_VERIFIED
            : NEXUS_GAME_ASSESS_PLAYABLE_LIMITATIONS;
    return true;
}

const char *nexus_game_assessment_name(
    enum nexus_game_assessment_status status) {
    switch (status) {
        case NEXUS_GAME_ASSESS_READY_TO_TEST:
            return "READY TO TEST";
        case NEXUS_GAME_ASSESS_VERIFIED:
            return "VERIFIED ON THIS CONFIGURATION";
        case NEXUS_GAME_ASSESS_PLAYABLE_LIMITATIONS:
            return "PLAYABLE WITH REPORTED LIMITATIONS";
        case NEXUS_GAME_ASSESS_MISSING_PREREQUISITES:
            return "MISSING REQUIRED RUNTIME OR DRIVER";
        case NEXUS_GAME_ASSESS_BLOCKED_ANTICHEAT:
            return "ANTI-CHEAT SUPPORT UNAVAILABLE OR UNKNOWN";
        case NEXUS_GAME_ASSESS_NEEDS_RETEST:
            return "RETEST REQUIRED FOR THIS HARDWARE/DRIVER";
        case NEXUS_GAME_ASSESS_TESTED_UNSUPPORTED:
            return "TESTED AND UNSUPPORTED";
        case NEXUS_GAME_ASSESS_INVALID:
        default:
            return "INVALID GAME PROFILE";
    }
}
