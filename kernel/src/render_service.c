#include "render_service.h"

#include "syscall.h"
#include "virgl_protocol.h"
#include "virtio_gpu.h"

#include <stddef.h>
#include <stdint.h>

#define NEXUS_RENDER_SERVICE_RESOURCE_SLOTS 64U

enum render_resource_state {
    RENDER_RESOURCE_FREE = 0U,
    RENDER_RESOURCE_CREATING,
    RENDER_RESOURCE_ACTIVE,
    RENDER_RESOURCE_DESTROYING
};

struct render_resource_record {
    uint32_t owner_pid;
    uint32_t resource_id;
    uint32_t width;
    uint32_t height;
    uint64_t pixel_count;
    enum render_resource_state state;
    bool busy;
};

static struct render_resource_record
    render_resources[NEXUS_RENDER_SERVICE_RESOURCE_SLOTS];

/*
 * The resource table is shared by CPUs. Disable local IRQs before taking
 * this ticket lock so an interrupt cannot recursively deadlock its owner.
 * The lock is short-held: no GPU command or fence wait occurs inside it.
 */
static volatile uint32_t render_lock_next_ticket;
static volatile uint32_t render_lock_serving_ticket;

#ifdef NEXUS_RENDER_SERVICE_HOST_TEST
/* Host tests model the single-threaded service table without privileged IRQ ops. */
static uint64_t render_disable_interrupts(void) { return 0U; }
static void render_restore_interrupts(uint64_t flags) { (void)flags; }
#else
/*
 * The resource table is shared by CPUs. Disable local IRQs before taking
 * this ticket lock so an interrupt cannot recursively deadlock its owner.
 * The lock is short-held: no GPU command or fence wait occurs inside it.
 */
static volatile uint32_t render_lock_next_ticket;
static volatile uint32_t render_lock_serving_ticket;

static uint64_t render_disable_interrupts(void) {
    uint64_t flags = 0U;
    __asm__ volatile ("pushfq; popq %0; cli"
                      : "=r"(flags) : : "memory");
    const uint32_t ticket = __atomic_fetch_add(
        &render_lock_next_ticket, 1U, __ATOMIC_RELAXED);
    while (__atomic_load_n(&render_lock_serving_ticket,
                           __ATOMIC_ACQUIRE) != ticket)
        __asm__ volatile ("pause" : : : "memory");
    return flags;
}

static void render_restore_interrupts(uint64_t flags) {
    __atomic_fetch_add(&render_lock_serving_ticket, 1U, __ATOMIC_RELEASE);
    if ((flags & (1ULL << 9)) != 0U)
        __asm__ volatile ("sti" : : : "memory");
}
#endif

static size_t render_owned_count(uint32_t owner_pid,
                                 uint64_t *owned_pixels) {
    size_t count = 0U;
    uint64_t pixels = 0U;
    for (size_t i = 0U; i < NEXUS_RENDER_SERVICE_RESOURCE_SLOTS; ++i) {
        const struct render_resource_record *record = &render_resources[i];
        if (record->owner_pid != owner_pid ||
            (record->state != RENDER_RESOURCE_ACTIVE &&
             record->state != RENDER_RESOURCE_CREATING &&
             record->state != RENDER_RESOURCE_DESTROYING))
            continue;
        ++count;
        if (pixels <= UINT64_MAX - record->pixel_count)
            pixels += record->pixel_count;
        else
            pixels = UINT64_MAX;
    }
    if (owned_pixels != NULL) *owned_pixels = pixels;
    return count;
}

static size_t render_active_count(void) {
    size_t count = 0U;
    for (size_t i = 0U; i < NEXUS_RENDER_SERVICE_RESOURCE_SLOTS; ++i)
        if (render_resources[i].state != RENDER_RESOURCE_FREE) ++count;
    return count;
}

static size_t render_find_resource(uint32_t owner_pid, uint32_t resource_id) {
    if (owner_pid == 0U || resource_id == 0U)
        return NEXUS_RENDER_SERVICE_RESOURCE_SLOTS;
    for (size_t i = 0U; i < NEXUS_RENDER_SERVICE_RESOURCE_SLOTS; ++i) {
        const struct render_resource_record *record = &render_resources[i];
        if (record->owner_pid == owner_pid &&
            record->resource_id == resource_id &&
            record->state == RENDER_RESOURCE_ACTIVE)
            return i;
    }
    return NEXUS_RENDER_SERVICE_RESOURCE_SLOTS;
}

void nexus_render_service_init(void) {
    const uint64_t flags = render_disable_interrupts();
    for (size_t i = 0U; i < NEXUS_RENDER_SERVICE_RESOURCE_SLOTS; ++i)
        render_resources[i] = (struct render_resource_record){0};
    render_restore_interrupts(flags);
}

int64_t nexus_render_device_query(
    uint32_t owner_pid, struct nexus_render_device_info *info) {
    if (owner_pid == 0U) return -NEXUS_ENODEV;
    if (info == NULL) return -NEXUS_EINVAL;

    struct nexus_virtio_gpu_3d_info gpu = {0};
    (void)virtio_gpu_3d_get_info(&gpu);
    const bool ready = virtio_gpu_active() &&
        gpu.virgl_feature_negotiated && gpu.context_created &&
        gpu.command_submission_ready;

    const uint64_t flags = render_disable_interrupts();
    const size_t caller_count = render_owned_count(owner_pid, NULL);
    const size_t active_count = render_active_count();
    render_restore_interrupts(flags);

    *info = (struct nexus_render_device_info){
        .structure_size = sizeof(struct nexus_render_device_info),
        .abi_version = NEXUS_RENDER_ABI_VERSION,
        .backend = ready ? NEXUS_RENDER_BACKEND_VIRTIO_VIRGL
                         : NEXUS_RENDER_BACKEND_NONE,
        .capabilities = ready
            ? NEXUS_RENDER_CAP_VIRGL_3D_CONTEXT |
              NEXUS_RENDER_CAP_COLOR_TARGETS |
              NEXUS_RENDER_CAP_COLOR_CLEAR |
              NEXUS_RENDER_CAP_COMPLETION_FENCES
            : 0U,
        .maximum_width = ready ? NEXUS_RENDER_MAX_RESOURCE_WIDTH : 0U,
        .maximum_height = ready ? NEXUS_RENDER_MAX_RESOURCE_HEIGHT : 0U,
        .maximum_resources_per_process =
            NEXUS_RENDER_MAX_RESOURCES_PER_PROCESS,
        .caller_resource_count = (uint32_t)caller_count,
        .resources_allocated = (uint32_t)active_count,
        .failed_submissions = gpu.failed_submissions,
        .last_submitted_fence = gpu.last_submitted_fence,
        .last_completed_fence = gpu.last_completed_fence
    };
    return 0;
}

int64_t nexus_render_resource_create(
    uint32_t owner_pid, const struct nexus_render_resource_desc *description,
    uint32_t *resource_id) {
    if (owner_pid == 0U) return -NEXUS_ENODEV;
    if (description == NULL || resource_id == NULL ||
        description->width == 0U || description->height == 0U ||
        description->width > NEXUS_RENDER_MAX_RESOURCE_WIDTH ||
        description->height > NEXUS_RENDER_MAX_RESOURCE_HEIGHT ||
        description->format != NEXUS_RENDER_FORMAT_BGRA8_UNORM ||
        description->usage != NEXUS_RENDER_USAGE_COLOR_TARGET)
        return -NEXUS_EINVAL;

    const uint64_t pixels =
        (uint64_t)description->width * (uint64_t)description->height;
    if (pixels == 0U || pixels > NEXUS_RENDER_MAX_RESOURCE_PIXELS)
        return -NEXUS_EINVAL;

    struct nexus_virtio_gpu_3d_info gpu = {0};
    if (!virtio_gpu_active() || !virtio_gpu_3d_get_info(&gpu) ||
        !gpu.virgl_feature_negotiated || !gpu.context_created ||
        !gpu.command_submission_ready)
        return -NEXUS_ENODEV;

    const uint64_t flags = render_disable_interrupts();
    uint64_t owned_pixels = 0U;
    const size_t owned_count = render_owned_count(owner_pid, &owned_pixels);
    size_t free_slot = NEXUS_RENDER_SERVICE_RESOURCE_SLOTS;
    for (size_t i = 0U; i < NEXUS_RENDER_SERVICE_RESOURCE_SLOTS; ++i) {
        if (render_resources[i].state == RENDER_RESOURCE_FREE) {
            free_slot = i;
            break;
        }
    }
    if (owned_count >= NEXUS_RENDER_MAX_RESOURCES_PER_PROCESS ||
        pixels > NEXUS_RENDER_MAX_PROCESS_PIXELS ||
        owned_pixels > NEXUS_RENDER_MAX_PROCESS_PIXELS - pixels) {
        render_restore_interrupts(flags);
        return -NEXUS_EAGAIN;
    }
    if (free_slot == NEXUS_RENDER_SERVICE_RESOURCE_SLOTS) {
        render_restore_interrupts(flags);
        return -NEXUS_EAGAIN;
    }

    render_resources[free_slot] = (struct render_resource_record){
        .owner_pid = owner_pid,
        .width = description->width,
        .height = description->height,
        .pixel_count = pixels,
        .state = RENDER_RESOURCE_CREATING,
        .busy = true
    };
    render_restore_interrupts(flags);

    /*
     * Translate the stable Nexus format/usage IDs to the first hardware
     * adapter's native resource description. The app never submits raw
     * Virgl/Gallium command words to the kernel.
     */
    const struct nexus_virtio_gpu_3d_resource_desc gpu_description = {
        .target = NEXUS_VIRGL_PIPE_TEXTURE_2D,
        .format = 1U, /* VIRGL_FORMAT_B8G8R8A8_UNORM */
        .bind = NEXUS_VIRGL_PIPE_BIND_RENDER_TARGET,
        .width = description->width,
        .height = description->height,
        .depth = 1U,
        .array_size = 1U,
        .last_level = 0U,
        .nr_samples = 1U,
        .flags = 0U
    };
    uint32_t created_id = 0U;
    if (!virtio_gpu_3d_resource_create(&gpu_description, &created_id) ||
        created_id == 0U) {
        const uint64_t cleanup_flags = render_disable_interrupts();
        render_resources[free_slot] =
            (struct render_resource_record){0};
        render_restore_interrupts(cleanup_flags);
        return -NEXUS_EIO;
    }

    const uint64_t commit_flags = render_disable_interrupts();
    render_resources[free_slot].resource_id = created_id;
    render_resources[free_slot].state = RENDER_RESOURCE_ACTIVE;
    render_resources[free_slot].busy = false;
    render_restore_interrupts(commit_flags);
    *resource_id = created_id;
    return 0;
}

int64_t nexus_render_resource_destroy(uint32_t owner_pid,
                                      uint32_t resource_id) {
    if (owner_pid == 0U) return -NEXUS_ENODEV;
    if (resource_id == 0U) return -NEXUS_EINVAL;

    const uint64_t flags = render_disable_interrupts();
    const size_t slot = render_find_resource(owner_pid, resource_id);
    if (slot == NEXUS_RENDER_SERVICE_RESOURCE_SLOTS) {
        render_restore_interrupts(flags);
        return -NEXUS_EACCES;
    }
    if (render_resources[slot].busy) {
        render_restore_interrupts(flags);
        return -NEXUS_EAGAIN;
    }
    render_resources[slot].busy = true;
    render_resources[slot].state = RENDER_RESOURCE_DESTROYING;
    render_restore_interrupts(flags);

    if (!virtio_gpu_3d_resource_destroy(resource_id)) {
        const uint64_t restore_flags = render_disable_interrupts();
        render_resources[slot].state = RENDER_RESOURCE_ACTIVE;
        render_resources[slot].busy = false;
        render_restore_interrupts(restore_flags);
        return -NEXUS_EIO;
    }

    const uint64_t clear_flags = render_disable_interrupts();
    render_resources[slot] = (struct render_resource_record){0};
    render_restore_interrupts(clear_flags);
    return 0;
}

int64_t nexus_render_resource_clear(uint32_t owner_pid,
                                    uint32_t resource_id,
                                    const uint32_t rgba[4],
                                    uint64_t *completed_fence) {
    if (owner_pid == 0U) return -NEXUS_ENODEV;
    if (resource_id == 0U || rgba == NULL)
        return -NEXUS_EINVAL;

    const uint64_t flags = render_disable_interrupts();
    const size_t slot = render_find_resource(owner_pid, resource_id);
    if (slot == NEXUS_RENDER_SERVICE_RESOURCE_SLOTS) {
        render_restore_interrupts(flags);
        return -NEXUS_EACCES;
    }
    if (render_resources[slot].busy) {
        render_restore_interrupts(flags);
        return -NEXUS_EAGAIN;
    }
    render_resources[slot].busy = true;
    render_restore_interrupts(flags);

    uint64_t fence = 0U;
    const bool cleared = virtio_gpu_3d_clear_rgba32(
        resource_id, rgba, &fence);

    const uint64_t release_flags = render_disable_interrupts();
    if (slot < NEXUS_RENDER_SERVICE_RESOURCE_SLOTS &&
        render_resources[slot].state == RENDER_RESOURCE_ACTIVE &&
        render_resources[slot].owner_pid == owner_pid &&
        render_resources[slot].resource_id == resource_id)
        render_resources[slot].busy = false;
    render_restore_interrupts(release_flags);

    if (!cleared) return -NEXUS_EIO;
    if (completed_fence != NULL) *completed_fence = fence;
    return 0;
}

bool nexus_render_process_cleanup(uint32_t owner_pid) {
    if (owner_pid == 0U) return false;
    bool success = true;
    for (;;) {
        uint32_t resource_id = 0U;
        const uint64_t flags = render_disable_interrupts();
        for (size_t i = 0U; i < NEXUS_RENDER_SERVICE_RESOURCE_SLOTS; ++i) {
            const struct render_resource_record *record = &render_resources[i];
            if (record->owner_pid != owner_pid ||
                (record->state != RENDER_RESOURCE_ACTIVE &&
                 record->state != RENDER_RESOURCE_DESTROYING))
                continue;
            resource_id = record->resource_id;
            break;
        }
        render_restore_interrupts(flags);
        if (resource_id == 0U) break;
        if (nexus_render_resource_destroy(owner_pid, resource_id) < 0) {
            success = false;
            break;
        }
    }
    return success;
}
