#include "nexus/app.h"

static const char backend_missing[] =
    "Nexus Render Service: no Virgl backend; using native 2D renderer\r\n";
static const char rendered[] =
    "Nexus Render Service: fenced color clear completed\r\n";

static void write_text(const char *text, uint64_t length) {
    (void)nexus_app_write(1U, text, (size_t)length);
}

void _start(void) {
    if (nexus_app_abi_version() != NEXUS_APP_ABI_VERSION)
        nexus_app_exit(2U);

    struct nexus_app_render_device_info device = {
        .structure_size = sizeof(device),
        .abi_version = NEXUS_APP_ABI_VERSION
    };
    if (nexus_app_render_query(&device) != 0)
        nexus_app_exit(3U);

    const uint32_t required =
        NEXUS_APP_RENDER_CAP_VIRGL_3D_CONTEXT |
        NEXUS_APP_RENDER_CAP_COLOR_TARGETS |
        NEXUS_APP_RENDER_CAP_COLOR_CLEAR |
        NEXUS_APP_RENDER_CAP_COMPLETION_FENCES;
    if (device.backend != NEXUS_APP_RENDER_BACKEND_VIRTIO_VIRGL ||
        (device.capabilities & required) != required) {
        write_text(backend_missing, sizeof(backend_missing) - 1U);
        nexus_app_exit(0U);
    }

    struct nexus_app_render_resource resource = {
        .structure_size = sizeof(resource),
        .abi_version = NEXUS_APP_ABI_VERSION,
        .width = 640U,
        .height = 360U,
        .format = NEXUS_APP_RENDER_FORMAT_BGRA8_UNORM,
        .usage = NEXUS_APP_RENDER_USAGE_COLOR_TARGET,
        .resource_id = 0U,
        .reserved = 0U
    };
    if (nexus_app_render_resource_create(&resource) != 0 ||
        resource.resource_id == 0U)
        nexus_app_exit(4U);

    /* IEEE-754 binary32 values for red=0.08, green=0.28, blue=0.62, alpha=1. */
    struct nexus_app_render_clear clear = {
        .structure_size = sizeof(clear),
        .abi_version = NEXUS_APP_ABI_VERSION,
        .resource_id = resource.resource_id,
        .reserved = 0U,
        .rgba = {0x3DA3D70AU, 0x3E8F5C29U, 0x3F1EB852U, 0x3F800000U},
        .completed_fence = 0U
    };
    if (nexus_app_render_clear(&clear) != 0 ||
        clear.completed_fence == 0U) {
        (void)nexus_app_render_resource_destroy(resource.resource_id);
        nexus_app_exit(5U);
    }

    if (nexus_app_render_resource_destroy(resource.resource_id) != 0)
        nexus_app_exit(6U);

    write_text(rendered, sizeof(rendered) - 1U);
    nexus_app_exit(0U);
}
