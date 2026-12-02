#include "render_service.h"

#include "syscall.h"
#include "virgl_protocol.h"
#include "virtio_gpu.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

static bool gpu_online;
static struct nexus_virtio_gpu_3d_info gpu_info;
static uint32_t next_resource_id;
static uint32_t created_resources;
static uint32_t destroyed_resources;
static uint32_t clear_calls;
static uint32_t fail_destroy_id;
static uint32_t last_clear_id;
static uint32_t last_clear_rgba[4];
static struct nexus_virtio_gpu_3d_resource_desc last_description;

bool virtio_gpu_active(void) { return gpu_online; }

bool virtio_gpu_3d_get_info(struct nexus_virtio_gpu_3d_info *info) {
    if (info == NULL) return false;
    *info = gpu_info;
    return true;
}

bool virtio_gpu_3d_resource_create(
    const struct nexus_virtio_gpu_3d_resource_desc *description,
    uint32_t *resource_id) {
    if (description == NULL || resource_id == NULL) return false;
    last_description = *description;
    *resource_id = next_resource_id++;
    ++created_resources;
    return true;
}

bool virtio_gpu_3d_resource_destroy(uint32_t resource_id) {
    if (resource_id == fail_destroy_id) return false;
    ++destroyed_resources;
    return true;
}

bool virtio_gpu_3d_clear_rgba32(uint32_t resource_id,
                               const uint32_t rgba[4],
                               uint64_t *completed_fence) {
    if (rgba == NULL) return false;
    last_clear_id = resource_id;
    for (size_t i = 0U; i < 4U; ++i) last_clear_rgba[i] = rgba[i];
    ++clear_calls;
    if (completed_fence != NULL) *completed_fence = 900U + clear_calls;
    return true;
}

static void reset_test(void) {
    nexus_render_service_init();
    gpu_online = false;
    gpu_info = (struct nexus_virtio_gpu_3d_info){0};
    next_resource_id = 100U;
    created_resources = 0U;
    destroyed_resources = 0U;
    clear_calls = 0U;
    fail_destroy_id = 0U;
    last_clear_id = 0U;
    last_description = (struct nexus_virtio_gpu_3d_resource_desc){0};
}

static struct nexus_render_resource_desc make_description(void) {
    return (struct nexus_render_resource_desc){
        .width = 1280U,
        .height = 720U,
        .format = NEXUS_RENDER_FORMAT_BGRA8_UNORM,
        .usage = NEXUS_RENDER_USAGE_COLOR_TARGET
    };
}

static void make_gpu_ready(void) {
    gpu_online = true;
    gpu_info = (struct nexus_virtio_gpu_3d_info){
        .virgl_feature_negotiated = true,
        .context_created = true,
        .command_submission_ready = true,
        .capset_id = 1U,
        .capset_max_version = 1U,
        .last_submitted_fence = 44U,
        .last_completed_fence = 44U
    };
}

static void test_device_query_fails_closed_without_a_real_backend(void) {
    reset_test();
    struct nexus_render_device_info info = {0};
    assert(nexus_render_device_query(10U, &info) == 0);
    assert(info.backend == NEXUS_RENDER_BACKEND_NONE);
    assert(info.capabilities == 0U);
    assert(info.maximum_width == 0U && info.maximum_height == 0U);

    struct nexus_render_resource_desc description = make_description();
    uint32_t resource_id = 0U;
    assert(nexus_render_resource_create(10U, &description,
        &resource_id) == -NEXUS_ENODEV);
    assert(created_resources == 0U);
}

static void test_native_resource_translation_and_process_ownership(void) {
    reset_test();
    make_gpu_ready();

    struct nexus_render_resource_desc description = make_description();
    uint32_t resource_id = 0U;
    assert(nexus_render_resource_create(10U, &description,
        &resource_id) == 0);
    assert(resource_id == 100U && created_resources == 1U);
    assert(last_description.target == NEXUS_VIRGL_PIPE_TEXTURE_2D);
    assert(last_description.format == 1U);
    assert(last_description.bind == NEXUS_VIRGL_PIPE_BIND_RENDER_TARGET);
    assert(last_description.width == description.width);
    assert(last_description.height == description.height);
    assert(last_description.depth == 1U);
    assert(last_description.array_size == 1U);
    assert(last_description.nr_samples == 1U);

    struct nexus_render_device_info info;
    assert(nexus_render_device_query(10U, &info) == 0);
    assert(info.backend == NEXUS_RENDER_BACKEND_VIRTIO_VIRGL);
    assert((info.capabilities & NEXUS_RENDER_CAP_VIRGL_3D_CONTEXT) != 0U);
    assert((info.capabilities & NEXUS_RENDER_CAP_COMPLETION_FENCES) != 0U);
    assert(info.caller_resource_count == 1U);
    assert(info.resources_allocated == 1U);
    assert(info.last_completed_fence == 44U);

    /* Another process cannot clear or destroy a guessed resource ID. */
    const uint32_t rgba[4] = {
        0x3F800000U, 0x3F000000U, 0x00000000U, 0x3F800000U
    };
    uint64_t fence = 0U;
    assert(nexus_render_resource_clear(11U, resource_id, rgba,
        &fence) == -NEXUS_EACCES);
    assert(nexus_render_resource_destroy(11U, resource_id) ==
        -NEXUS_EACCES);
    assert(clear_calls == 0U && destroyed_resources == 0U);

    assert(nexus_render_resource_clear(10U, resource_id, rgba,
        &fence) == 0);
    assert(clear_calls == 1U && last_clear_id == resource_id);
    assert(last_clear_rgba[0] == rgba[0] &&
           last_clear_rgba[3] == rgba[3]);
    assert(fence == 901U);
    assert(nexus_render_resource_destroy(10U, resource_id) == 0);
    assert(destroyed_resources == 1U);
    assert(nexus_render_device_query(10U, &info) == 0);
    assert(info.caller_resource_count == 0U);
}

static void test_dimension_format_and_per_process_budgets(void) {
    reset_test();
    make_gpu_ready();
    struct nexus_render_resource_desc description = make_description();
    uint32_t resource_id = 0U;

    description.width = 0U;
    assert(nexus_render_resource_create(20U, &description,
        &resource_id) == -NEXUS_EINVAL);
    description = make_description();
    description.width = NEXUS_RENDER_MAX_RESOURCE_WIDTH + 1U;
    assert(nexus_render_resource_create(20U, &description,
        &resource_id) == -NEXUS_EINVAL);
    description = make_description();
    description.format = 99U;
    assert(nexus_render_resource_create(20U, &description,
        &resource_id) == -NEXUS_EINVAL);
    description = make_description();
    description.usage = 0U;
    assert(nexus_render_resource_create(20U, &description,
        &resource_id) == -NEXUS_EINVAL);
    description = (struct nexus_render_resource_desc){
        .width = 4096U, .height = 4096U,
        .format = NEXUS_RENDER_FORMAT_BGRA8_UNORM,
        .usage = NEXUS_RENDER_USAGE_COLOR_TARGET
    };
    assert(nexus_render_resource_create(20U, &description,
        &resource_id) == -NEXUS_EINVAL); /* per-resource pixel cap */

    description = (struct nexus_render_resource_desc){
        .width = 1024U, .height = 1024U,
        .format = NEXUS_RENDER_FORMAT_BGRA8_UNORM,
        .usage = NEXUS_RENDER_USAGE_COLOR_TARGET
    };
    for (uint32_t i = 0U; i < NEXUS_RENDER_MAX_RESOURCES_PER_PROCESS; ++i)
        assert(nexus_render_resource_create(20U, &description,
            &resource_id) == 0);
    assert(nexus_render_resource_create(20U, &description,
        &resource_id) == -NEXUS_EAGAIN);
    /* Resource ownership/budgets are scoped to the calling application. */
    assert(nexus_render_resource_create(21U, &description,
        &resource_id) == 0);
}

static void test_process_cleanup_and_failed_destroy_are_visible(void) {
    reset_test();
    make_gpu_ready();
    struct nexus_render_resource_desc description = make_description();
    uint32_t resource_id = 0U;
    assert(nexus_render_resource_create(33U, &description,
        &resource_id) == 0);

    fail_destroy_id = resource_id;
    assert(!nexus_render_process_cleanup(33U));
    struct nexus_render_device_info info;
    assert(nexus_render_device_query(33U, &info) == 0);
    assert(info.caller_resource_count == 1U);

    fail_destroy_id = 0U;
    assert(nexus_render_process_cleanup(33U));
    assert(nexus_render_device_query(33U, &info) == 0);
    assert(info.caller_resource_count == 0U);
    assert(destroyed_resources == 1U);
    assert(!nexus_render_process_cleanup(0U));
}

int main(void) {
    test_device_query_fails_closed_without_a_real_backend();
    test_native_resource_translation_and_process_ownership();
    test_dimension_format_and_per_process_budgets();
    test_process_cleanup_and_failed_destroy_are_visible();
    puts("NEXUS NATIVE RENDER SERVICE TESTS PASSED");
    return 0;
}
