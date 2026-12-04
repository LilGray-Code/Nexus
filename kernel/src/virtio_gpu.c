#include "virtio_gpu.h"

#include "gpu.h"
#include "memory.h"
#include "pci.h"
#include "serial.h"
#include "timer.h"
#include "virtio_pci.h"
#include "virgl_protocol.h"

#include <stddef.h>
#include <stdint.h>

#define VIRTIO_GPU_QUEUE_CONTROL 0U
#define VIRTIO_GPU_QUEUE_SIZE 8U
#define VIRTIO_GPU_RESOURCE_ID 1U
#define VIRTIO_GPU_SCANOUT_ID 0U
#define VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM 2U
#define VIRTIO_GPU_CMD_GET_DISPLAY_INFO 0x0100U
#define VIRTIO_GPU_CMD_RESOURCE_CREATE_2D 0x0101U
#define VIRTIO_GPU_CMD_RESOURCE_UNREF 0x0102U
#define VIRTIO_GPU_CMD_SET_SCANOUT 0x0103U
#define VIRTIO_GPU_CMD_RESOURCE_FLUSH 0x0104U
#define VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D 0x0105U
#define VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING 0x0106U
#define VIRTIO_GPU_CMD_GET_CAPSET_INFO 0x0108U
#define VIRTIO_GPU_CMD_GET_EDID 0x010AU
#define VIRTIO_GPU_CMD_CTX_CREATE 0x0200U
#define VIRTIO_GPU_CMD_CTX_DESTROY 0x0201U
#define VIRTIO_GPU_CMD_CTX_ATTACH_RESOURCE 0x0202U
#define VIRTIO_GPU_CMD_CTX_DETACH_RESOURCE 0x0203U
#define VIRTIO_GPU_CMD_RESOURCE_CREATE_3D 0x0204U
#define VIRTIO_GPU_CMD_SUBMIT_3D 0x0207U
#define VIRTIO_GPU_RESP_OK_NODATA 0x1100U
#define VIRTIO_GPU_RESP_OK_DISPLAY_INFO 0x1101U
#define VIRTIO_GPU_RESP_ERR_UNSPEC 0x1200U
#define VIRTIO_GPU_RESP_OK_CAPSET_INFO 0x1102U
#define VIRTIO_GPU_RESP_OK_EDID 0x1104U
#define VIRTIO_GPU_F_VIRGL (1U << 0)
#define VIRTIO_GPU_F_EDID (1U << 1)
#define VIRTIO_GPU_F_CONTEXT_INIT (1U << 4)
#define VIRTIO_GPU_FLAG_FENCE (1U << 0)
#define VIRTIO_GPU_CAPSET_VIRGL 1U
#define VIRTIO_GPU_CAPSET_VIRGL2 2U
#define VIRTIO_GPU_CAPSET_GFXSTREAM 3U
#define VIRTIO_GPU_CAPSET_VENUS 4U
#define VIRTIO_GPU_CONTEXT_ID 1U
#define VIRTIO_GPU_MAX_3D_RESOURCES 64U
#define VIRTIO_GPU_MAX_3D_DIMENSION 16384U
#define VIRTIO_GPU_COMMAND_TIMEOUT 200U
#define VIRTIO_GPU_COMMAND_BYTES 65536U
#define VIRTIO_GPU_RESPONSE_OFFSET VIRTIO_GPU_COMMAND_BYTES
#define VIRTIO_GPU_RESPONSE_CAPACITY 1088U
#define VIRTIO_GPU_COMMAND_POOL_PAGES \
    ((VIRTIO_GPU_RESPONSE_OFFSET + 4096U + NEXUS_PAGE_SIZE - 1U) / \
     NEXUS_PAGE_SIZE)
#define VIRTIO_GPU_MAX_CAPSET_INDICES 32U

struct virtio_gpu_header {
    uint32_t type;
    uint32_t flags;
    uint64_t fence_id;
    uint32_t context_id;
    uint32_t padding;
} __attribute__((packed));

_Static_assert(sizeof(struct virtio_gpu_header) == 24U,
               "VirtIO GPU control header ABI");

struct virtio_gpu_get_capset_info {
    struct virtio_gpu_header header;
    uint32_t capset_index;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_resp_capset_info {
    struct virtio_gpu_header header;
    uint32_t capset_id;
    uint32_t max_version;
    uint32_t max_size;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_ctx_create {
    struct virtio_gpu_header header;
    uint32_t name_length;
    uint32_t context_init;
    char debug_name[64];
} __attribute__((packed));

struct virtio_gpu_ctx_destroy {
    struct virtio_gpu_header header;
} __attribute__((packed));

struct virtio_gpu_submit_3d {
    struct virtio_gpu_header header;
    uint32_t size;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_ctx_resource {
    struct virtio_gpu_header header;
    uint32_t resource_id;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_resource_unref {
    struct virtio_gpu_header header;
    uint32_t resource_id;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_resource_create_3d {
    struct virtio_gpu_header header;
    uint32_t resource_id;
    uint32_t target;
    uint32_t format;
    uint32_t bind;
    uint32_t width;
    uint32_t height;
    uint32_t depth;
    uint32_t array_size;
    uint32_t last_level;
    uint32_t nr_samples;
    uint32_t flags;
    uint32_t padding;
} __attribute__((packed));

_Static_assert(sizeof(struct virtio_gpu_ctx_resource) == 32U,
               "VirtIO GPU context resource command ABI");
_Static_assert(sizeof(struct virtio_gpu_resource_create_3d) == 72U,
               "VirtIO GPU 3D resource command ABI");

struct virtio_gpu_rectangle {
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
} __attribute__((packed));

struct virtio_gpu_display_one {
    struct virtio_gpu_rectangle rectangle;
    uint32_t enabled;
    uint32_t flags;
} __attribute__((packed));

struct virtio_gpu_resp_display_info {
    struct virtio_gpu_header header;
    struct virtio_gpu_display_one scanouts[
        NEXUS_VIRTIO_GPU_MAX_SCANOUTS];
} __attribute__((packed));

_Static_assert(sizeof(struct virtio_gpu_rectangle) == 16U,
               "VirtIO GPU display rectangle ABI");
_Static_assert(sizeof(struct virtio_gpu_display_one) == 24U,
               "VirtIO GPU display scanout ABI");
_Static_assert(sizeof(struct virtio_gpu_resp_display_info) == 408U,
               "VirtIO GPU display info response ABI");

struct virtio_gpu_create_2d {
    struct virtio_gpu_header header;
    uint32_t resource_id;
    uint32_t format;
    uint32_t width;
    uint32_t height;
} __attribute__((packed));

struct virtio_gpu_memory_entry {
    uint64_t address;
    uint32_t length;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_attach_backing {
    struct virtio_gpu_header header;
    uint32_t resource_id;
    uint32_t entry_count;
    struct virtio_gpu_memory_entry entry;
} __attribute__((packed));

struct virtio_gpu_set_scanout {
    struct virtio_gpu_header header;
    struct virtio_gpu_rectangle rectangle;
    uint32_t scanout_id;
    uint32_t resource_id;
} __attribute__((packed));

struct virtio_gpu_transfer {
    struct virtio_gpu_header header;
    struct virtio_gpu_rectangle rectangle;
    uint64_t offset;
    uint32_t resource_id;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_flush {
    struct virtio_gpu_header header;
    struct virtio_gpu_rectangle rectangle;
    uint32_t resource_id;
    uint32_t padding;
} __attribute__((packed));

static struct nexus_virtio_pci transport;
static struct nexus_virtio_queue control_queue;
static bool active;
static uint64_t width_pixels;
static uint64_t height_pixels;
static uint64_t pitch_bytes;
static uint32_t selected_scanout_id;
static uint32_t device_scanout_count;
static uint32_t device_capset_count;
static struct nexus_virtio_gpu_display_info display_inventory;
static uint32_t original_scanout_x[NEXUS_VIRTIO_GPU_MAX_SCANOUTS];
static uint32_t original_scanout_y[NEXUS_VIRTIO_GPU_MAX_SCANOUTS];
static uint32_t active_scanout_count;
static uint32_t original_scanout_width[NEXUS_VIRTIO_GPU_MAX_SCANOUTS];
static uint32_t original_scanout_height[NEXUS_VIRTIO_GPU_MAX_SCANOUTS];
static uint32_t current_scanout_rect_width[NEXUS_VIRTIO_GPU_MAX_SCANOUTS];
static uint32_t current_scanout_rect_height[NEXUS_VIRTIO_GPU_MAX_SCANOUTS];
static uint64_t framebuffer_physical;
static uint64_t framebuffer_pages;
static volatile uint8_t *framebuffer_memory;
static uint64_t command_physical;
static uint64_t command_pages;
static volatile uint8_t *command_memory;
static bool virgl_feature_negotiated;
static bool virgl_context_created;
static bool virgl_command_submission_ready;
static bool virgl_smoke_test_in_progress;
static uint32_t virgl_capset_id;
static uint32_t virgl_capset_max_version;
static uint32_t virgl_capset_max_size;
static bool gfxstream_capset_available;
static uint32_t gfxstream_capset_max_version;
static uint32_t gfxstream_capset_max_size;
static bool venus_capset_available;
static uint32_t venus_capset_max_version;
static uint32_t venus_capset_max_size;
static uint64_t virgl_next_fence;
static uint64_t virgl_last_submitted_fence;
static uint64_t virgl_last_completed_fence;
static uint32_t virgl_failed_submissions;
static volatile uint32_t command_queue_lock;
static volatile uint32_t resource_table_lock;
static uint32_t next_3d_resource_id = VIRTIO_GPU_RESOURCE_ID + 1U;
struct virtio_gpu_tracked_resource {
    bool allocated;
    bool attached;
    uint32_t resource_id;
    struct nexus_virtio_gpu_3d_resource_desc description;
};


struct virtio_gpu_get_edid {
    struct virtio_gpu_header header;
    uint32_t scanout;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_resp_edid {
    struct virtio_gpu_header header;
    uint32_t size;
    uint32_t padding;
    uint8_t edid[1024];
} __attribute__((packed));

_Static_assert(sizeof(struct virtio_gpu_get_edid) == 32U,
               "VirtIO GPU GET_EDID request ABI");
_Static_assert(sizeof(struct virtio_gpu_resp_edid) == 1056U,
               "VirtIO GPU EDID response ABI");
static struct virtio_gpu_tracked_resource
    tracked_resources[VIRTIO_GPU_MAX_3D_RESOURCES];
static uint32_t tracked_resource_count;
static uint32_t tracked_resource_total_created;
static uint32_t virgl_clear_commands_fenced;

#define VIRTIO_GPU_RENDER_SWATCH_COUNT 48U
#define VIRTIO_GPU_RENDER_BATCH_DWORDS 14000U
#define VIRTIO_GPU_VIRGL_FORMAT_BGRA8_UNORM 1U
#define VIRTIO_GPU_VIRGL_BIND_RENDER_TARGET (1U << 1)
#define VIRTIO_GPU_VIRGL_BIND_BLENDABLE (1U << 2)
#define VIRTIO_GPU_VIRGL_BIND_SAMPLER_VIEW (1U << 3)
#define VIRTIO_GPU_VIRGL_BIND_DISPLAY_TARGET (1U << 7)
#define VIRTIO_GPU_VIRGL_BIND_SCANOUT (1U << 19)

struct virtio_gpu_render_swatch {
    uint32_t resource_id;
    uint32_t rgba;
    bool valid;
};
static bool virgl_2d_renderer_active;
static uint32_t virgl_2d_render_resource;
static uint32_t virgl_2d_render_width;
static uint32_t virgl_2d_render_height;
static struct virtio_gpu_render_swatch
    virgl_2d_swatches[VIRTIO_GPU_RENDER_SWATCH_COUNT];
static uint32_t virgl_2d_next_swatch;
/* The 56 KiB command staging buffer is allocated only when a compatible
 * Virgl renderer is started. Keeping it out of .bss avoids bloating the
 * fixed early-kernel data mapping on machines that never expose Virgl.
 */
#define VIRTIO_GPU_RENDER_BATCH_BYTES \
    (VIRTIO_GPU_RENDER_BATCH_DWORDS * sizeof(uint32_t))
#define VIRTIO_GPU_RENDER_BATCH_PAGES \
    ((VIRTIO_GPU_RENDER_BATCH_BYTES + NEXUS_PAGE_SIZE - 1U) / NEXUS_PAGE_SIZE)
static uint32_t *virgl_2d_batch;
static uint64_t virgl_2d_batch_physical;
static uint64_t virgl_2d_batch_pages;
static size_t virgl_2d_batch_dwords;
static uint32_t virgl_2d_batch_blits;
static uint64_t virgl_2d_completed_blits;
static uint64_t virgl_2d_completed_frames;
static bool virgl_2d_first_frame_logged;
static struct nexus_graphics_damage virgl_2d_damage;
static bool virgl_2d_damage_valid;
static volatile uint32_t virgl_2d_renderer_lock;
static uint32_t virgl_last_clear_resource_id;
static size_t gpu_find_tracked_resource(uint32_t resource_id);
static bool gpu_resource_destroy_locked(uint32_t resource_id);
static bool gpu_resource_unref(uint32_t resource_id);

static void zero_bytes(volatile uint8_t *output, size_t length) {
    for (size_t i = 0U; i < length; ++i) output[i] = 0U;
}

static void copy_bytes(volatile uint8_t *output, const uint8_t *input,
                       size_t length) {
    for (size_t i = 0U; i < length; ++i) output[i] = input[i];
}

static void copy_from_volatile(uint8_t *output,
                               const volatile uint8_t *input,
                               size_t length) {
    for (size_t i = 0U; i < length; ++i) output[i] = input[i];
}

static uint32_t read_le32(const volatile uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t read_le64(const volatile uint8_t *p) {
    return (uint64_t)read_le32(p) |
           ((uint64_t)read_le32(p + 4U) << 32);
}

static void gpu_command_queue_lock(void) {
    while (__atomic_exchange_n(&command_queue_lock, 1U,
                               __ATOMIC_ACQUIRE) != 0U)
        __asm__ volatile ("pause" ::: "memory");
}

static void gpu_command_queue_unlock(void) {
    __atomic_store_n(&command_queue_lock, 0U, __ATOMIC_RELEASE);
}

static void gpu_resource_table_lock(void) {
    while (__atomic_exchange_n(&resource_table_lock, 1U,
                               __ATOMIC_ACQUIRE) != 0U)
        __asm__ volatile ("pause" ::: "memory");
}

static void gpu_resource_table_unlock(void) {
    __atomic_store_n(&resource_table_lock, 0U, __ATOMIC_RELEASE);
}

static struct virtio_gpu_header make_header(uint32_t type) {
    return (struct virtio_gpu_header){
        .type = type,
        .flags = 0U,
        .fence_id = 0U,
        .context_id = 0U,
        .padding = 0U
    };
}

static bool submit_command_raw(const void *command,
                               size_t command_length,
                               uint32_t *response_type,
                               uint32_t *response_length,
                               void *response_payload,
                               size_t response_payload_capacity) {
    if (!active || command == NULL || command_length == 0U ||
        command_length > VIRTIO_GPU_COMMAND_BYTES ||
        command_memory == NULL || response_type == NULL ||
        response_length == NULL ||
        (response_payload == NULL && response_payload_capacity != 0U))
        return false;

    gpu_command_queue_lock();
    zero_bytes(command_memory, command_length);
    copy_bytes(command_memory, (const uint8_t *)command, command_length);
    zero_bytes(command_memory + VIRTIO_GPU_RESPONSE_OFFSET,
               VIRTIO_GPU_RESPONSE_CAPACITY);

    uint32_t actual_response_length = 0U;
    if (!virtio_pci_queue_submit_pair(
            &control_queue, command_physical, (uint32_t)command_length,
            command_physical + VIRTIO_GPU_RESPONSE_OFFSET,
            VIRTIO_GPU_RESPONSE_CAPACITY, VIRTIO_GPU_COMMAND_TIMEOUT,
            &actual_response_length)) {
        serial_write("VIRTIO GPU: control queue command timed out or failed type=");
        serial_write_hex(read_le32(command_memory));
        serial_write(" avail=");
        serial_write_hex(control_queue.available_index);
        serial_write(" used=");
        serial_write_hex(control_queue.last_used_index);
        serial_write("\r\n");
        gpu_command_queue_unlock();
        return false;
    }
    if (actual_response_length < sizeof(struct virtio_gpu_header)) {
        gpu_command_queue_unlock();
        return false;
    }
    if (response_payload != NULL) {
        if (actual_response_length > response_payload_capacity) {
            gpu_command_queue_unlock();
            return false;
        }
        copy_from_volatile((uint8_t *)response_payload,
            command_memory + VIRTIO_GPU_RESPONSE_OFFSET,
            actual_response_length);
    }
    *response_type =
        read_le32(command_memory + VIRTIO_GPU_RESPONSE_OFFSET);
    *response_length = actual_response_length;
    gpu_command_queue_unlock();
    return true;
}

static bool submit_command(const void *command, size_t command_length) {
    uint32_t response_type = 0U, response_length = 0U;
    if (!submit_command_raw(command, command_length,
                            &response_type, &response_length,
                            NULL, 0U)) return false;
    if (response_type != VIRTIO_GPU_RESP_OK_NODATA) {
        serial_write("VIRTIO GPU: device rejected command type=");
        serial_write_hex(response_type);
        serial_write("\r\n");
        return false;
    }
    return response_length >= sizeof(struct virtio_gpu_header);
}

static void gpu_read_device_configuration(void) {
    device_scanout_count = 0U;
    device_capset_count = 0U;
    volatile uint8_t *config = virtio_pci_device_config(&transport);
    if (config == NULL || transport.device_config_length < 16U) {
        serial_write("VIRTIO GPU: device configuration does not expose full scanout/capset counts\r\n");
        return;
    }

    const uint32_t scanouts = read_le32(config + 8U);
    const uint32_t capsets = read_le32(config + 12U);
    if (scanouts == 0U || scanouts > NEXUS_VIRTIO_GPU_MAX_SCANOUTS) {
        serial_write("VIRTIO GPU: invalid advertised scanout count=");
        serial_write_hex(scanouts);
        serial_write("\r\n");
    } else {
        device_scanout_count = scanouts;
    }
    if (capsets > VIRTIO_GPU_MAX_CAPSET_INDICES) {
        serial_write("VIRTIO GPU: capset list exceeds bounded discovery limit; entries beyond limit ignored\r\n");
        device_capset_count = VIRTIO_GPU_MAX_CAPSET_INDICES;
    } else {
        device_capset_count = capsets;
    }
    serial_write("VIRTIO GPU: advertised scanouts/capsets=");
    serial_write_hex(device_scanout_count);
    serial_write("/");
    serial_write_hex(device_capset_count);
    serial_write("\r\n");
}

static const struct nexus_pci_device *find_virtio_gpu(void) {
    for (uint32_t i = 0U; i < pci_stored_device_count(); ++i) {
        const struct nexus_pci_device *pci = pci_device_at(i);
        if (pci != NULL && pci->vendor_id == NEXUS_VIRTIO_PCI_VENDOR &&
            pci->device_id == NEXUS_VIRTIO_PCI_DEVICE_GPU) return pci;
    }
    return NULL;
}

static bool gpu_virgl_query_capset(void) {
    if (!virgl_feature_negotiated) return false;
    bool found = false;
    for (uint32_t index = 0U;
         index < device_capset_count; ++index) {
        const struct virtio_gpu_get_capset_info request = {
            .header = make_header(VIRTIO_GPU_CMD_GET_CAPSET_INFO),
            .capset_index = index,
            .padding = 0U
        };
        uint32_t response_type = 0U, response_length = 0U;
        uint8_t response[sizeof(struct virtio_gpu_resp_capset_info)];
        if (!submit_command_raw(&request, sizeof(request),
                                &response_type, &response_length,
                                response, sizeof(response)))
            return false;
        if (response_type != VIRTIO_GPU_RESP_OK_CAPSET_INFO)
            break;
        if (response_length < sizeof(struct virtio_gpu_resp_capset_info))
            return false;
        const uint32_t id = read_le32(response + 24U);
        const uint32_t version = read_le32(response + 28U);
        const uint32_t size = read_le32(response + 32U);
        const bool context_init_supported =
            (transport.features & ((uint64_t)1U << VIRTIO_GPU_F_CONTEXT_INIT)) != 0U;
        if (version == 0U || size == 0U) continue;
        if (id == VIRTIO_GPU_CAPSET_GFXSTREAM) {
            gfxstream_capset_available = true;
            gfxstream_capset_max_version = version;
            gfxstream_capset_max_size = size;
            continue;
        }
        if (id == VIRTIO_GPU_CAPSET_VENUS) {
            venus_capset_available = true;
            venus_capset_max_version = version;
            venus_capset_max_size = size;
            continue;
        }
        if (id != VIRTIO_GPU_CAPSET_VIRGL &&
            id != VIRTIO_GPU_CAPSET_VIRGL2) continue;
        /* Without CONTEXT_INIT, the host chooses its default context type.
         * Do not advertise an explicitly discovered VIRGL2 capset as the
         * selected context unless the guest can request that capset.
         */
        if (id == VIRTIO_GPU_CAPSET_VIRGL2 && !context_init_supported)
            continue;
        if (!found || (context_init_supported &&
                       id == VIRTIO_GPU_CAPSET_VIRGL2)) {
            virgl_capset_id = id;
            virgl_capset_max_version = version;
            virgl_capset_max_size = size;
            found = true;
        }
    }
    return found;
}

static bool gpu_virgl_create_context(void) {
    if (!gpu_virgl_query_capset()) return false;
    static const char name[] = "Nexus Virgl Context";
    struct virtio_gpu_ctx_create create = {
        .header = make_header(VIRTIO_GPU_CMD_CTX_CREATE),
        .name_length = (uint32_t)(sizeof(name) - 1U),
        .context_init =
            (transport.features & ((uint64_t)1U << VIRTIO_GPU_F_CONTEXT_INIT)) != 0U
            ? virgl_capset_id : 0U
    };
    create.header.context_id = VIRTIO_GPU_CONTEXT_ID;
    for (size_t i = 0U; i < sizeof(name); ++i)
        create.debug_name[i] = name[i];
    if (!submit_command(&create, sizeof(create))) return false;
    virgl_context_created = true;
    return true;
}

static void gpu_virgl_destroy_context(void) {
    gpu_resource_table_lock();
    if (!active || !virgl_context_created) {
        gpu_resource_table_unlock();
        return;
    }

    /* Exclude concurrent create/clear/destroy operations for the entire
     * lifetime transition. Each helper below assumes this lock is held.
     */
    for (size_t i = 0U; i < VIRTIO_GPU_MAX_3D_RESOURCES; ++i) {
        if (tracked_resources[i].allocated)
            (void)gpu_resource_destroy_locked(
                tracked_resources[i].resource_id);
    }

    const struct virtio_gpu_ctx_destroy destroy = {
        .header = {
            .type = VIRTIO_GPU_CMD_CTX_DESTROY,
            .flags = 0U,
            .fence_id = 0U,
            .context_id = VIRTIO_GPU_CONTEXT_ID,
            .padding = 0U
        }
    };
    if (submit_command(&destroy, sizeof(destroy))) {
        virgl_context_created = false;
        /* A detach failure is recoverable once the context is gone: retry
         * RESOURCE_UNREF without a context detach to avoid leaking handles.
         */
        for (size_t i = 0U; i < VIRTIO_GPU_MAX_3D_RESOURCES; ++i) {
            struct virtio_gpu_tracked_resource *resource =
                &tracked_resources[i];
            if (!resource->allocated) continue;
            if (gpu_resource_unref(resource->resource_id)) {
                *resource = (struct virtio_gpu_tracked_resource){0};
                if (tracked_resource_count != 0U) --tracked_resource_count;
            }
        }
    }
    virgl_command_submission_ready = false;
    gpu_set_virtio_3d_submission_ready(false, 0U);
    gpu_resource_table_unlock();
}

static bool gpu_virgl_start(void) {
    virgl_feature_negotiated =
        device_capset_count != 0U &&
        (transport.features & ((uint64_t)1U << VIRTIO_GPU_F_VIRGL)) != 0U;
    virgl_context_created = false;
    virgl_command_submission_ready = false;
    virgl_smoke_test_in_progress = false;
    virgl_capset_id = 0U;
    virgl_capset_max_version = 0U;
    virgl_capset_max_size = 0U;
    gfxstream_capset_available = false;
    gfxstream_capset_max_version = 0U;
    gfxstream_capset_max_size = 0U;
    venus_capset_available = false;
    venus_capset_max_version = 0U;
    venus_capset_max_size = 0U;
    virgl_next_fence = 1U;
    virgl_last_submitted_fence = 0U;
    virgl_last_completed_fence = 0U;
    virgl_failed_submissions = 0U;
    next_3d_resource_id = VIRTIO_GPU_RESOURCE_ID + 1U;
    tracked_resource_count = 0U;
    tracked_resource_total_created = 0U;
    virgl_clear_commands_fenced = 0U;
    virgl_2d_renderer_active = false;
    virgl_2d_render_resource = 0U;
    virgl_2d_render_width = 0U;
    virgl_2d_render_height = 0U;
    virgl_2d_batch_dwords = 0U;
    virgl_2d_batch_blits = 0U;
    virgl_2d_completed_blits = 0U;
    virgl_2d_completed_frames = 0U;
    virgl_2d_first_frame_logged = false;
    virgl_2d_damage = (struct nexus_graphics_damage){0};
    virgl_2d_damage_valid = false;
    virgl_2d_next_swatch = 0U;
    for (uint32_t i = 0U; i < VIRTIO_GPU_RENDER_SWATCH_COUNT; ++i)
        virgl_2d_swatches[i] = (struct virtio_gpu_render_swatch){0};
    virgl_last_clear_resource_id = 0U;
    for (size_t i = 0U; i < VIRTIO_GPU_MAX_3D_RESOURCES; ++i)
        tracked_resources[i] = (struct virtio_gpu_tracked_resource){0};
    gpu_set_virtio_3d_submission_ready(false, 0U);

    if (!virgl_feature_negotiated) {
        serial_write("VIRTIO GPU: host does not advertise Virgl 3D support\r\n");
        return false;
    }
    if (!gpu_virgl_create_context()) {
        serial_write("VIRTIO GPU: Virgl feature present but no usable 3D capset/context\r\n");
        return false;
    }

    /* A zero-length NOP verifies the context-specific command path and fence
     * completion without claiming that a rendering workload was executed.
     */
    const uint32_t virgl_nop = 0U;
    virgl_smoke_test_in_progress = true;
    const bool smoke_test_ok =
        virtio_gpu_3d_submit(&virgl_nop, sizeof(virgl_nop), NULL);
    virgl_smoke_test_in_progress = false;
    if (!smoke_test_ok) {
        gpu_virgl_destroy_context();
        serial_write("VIRTIO GPU: Virgl command/fence smoke test failed\r\n");
        return false;
    }
    virgl_command_submission_ready = true;
    gpu_set_virtio_3d_submission_ready(true, virgl_capset_id);
    serial_write("VIRTIO GPU: Virgl context and fence-backed command queue ready\r\n");
    return true;
}

static bool gpu_query_display_info(uint64_t preferred_width,
                                   uint64_t preferred_height) {
    const struct virtio_gpu_header request =
        make_header(VIRTIO_GPU_CMD_GET_DISPLAY_INFO);
    uint32_t response_type = 0U, response_length = 0U;
    uint8_t response[sizeof(struct virtio_gpu_resp_display_info)];
    if (!submit_command_raw(&request, sizeof(request),
                            &response_type, &response_length,
                            response, sizeof(response)) ||
        response_type != VIRTIO_GPU_RESP_OK_DISPLAY_INFO ||
        response_length < sizeof(struct virtio_gpu_resp_display_info)) {
        display_inventory.valid = false;
        selected_scanout_id = VIRTIO_GPU_SCANOUT_ID;
        serial_write("VIRTIO GPU: display-info query unavailable; defaulting to scanout 0\r\n");
        return false;
    }

    display_inventory = (struct nexus_virtio_gpu_display_info){0};
    if (device_scanout_count == 0U) {
        display_inventory = (struct nexus_virtio_gpu_display_info){0};
        selected_scanout_id = VIRTIO_GPU_SCANOUT_ID;
        return false;
    }
    display_inventory.valid = true;
    display_inventory.scanout_count = device_scanout_count;
    bool have_enabled = false;
    bool have_exact = false;
    uint32_t selected = VIRTIO_GPU_SCANOUT_ID;

    for (uint32_t i = 0U; i < device_scanout_count; ++i) {
        const size_t offset = sizeof(struct virtio_gpu_header) +
            (size_t)i * sizeof(struct virtio_gpu_display_one);
        struct nexus_virtio_gpu_scanout_info *saved =
            &display_inventory.scanouts[i];
        saved->x = read_le32(response + offset);
        saved->y = read_le32(response + offset + 4U);
        original_scanout_x[i] = saved->x;
        original_scanout_y[i] = saved->y;
        saved->width = read_le32(response + offset + 8U);
        saved->height = read_le32(response + offset + 12U);
        original_scanout_width[i] = saved->width;
        original_scanout_height[i] = saved->height;
        current_scanout_rect_width[i] = saved->width;
        current_scanout_rect_height[i] = saved->height;
        saved->enabled = read_le32(response + offset + 16U) != 0U;
        saved->flags = read_le32(response + offset + 20U);
        if (!saved->enabled || saved->width == 0U ||
            saved->height == 0U) continue;

        if (!have_enabled) {
            selected = i;
            have_enabled = true;
        }
        if (!have_exact && saved->width == preferred_width &&
            saved->height == preferred_height) {
            selected = i;
            have_exact = true;
        }
    }

    selected_scanout_id = have_enabled ? selected : VIRTIO_GPU_SCANOUT_ID;
    display_inventory.selected_scanout = selected_scanout_id;
    serial_write("VIRTIO GPU: scanouts discovered/enabled/selected=");
    serial_write_hex(display_inventory.scanout_count);
    serial_write("/");
    uint32_t enabled_count = 0U;
    for (uint32_t i = 0U; i < display_inventory.scanout_count; ++i) {
        const struct nexus_virtio_gpu_scanout_info *scanout =
            &display_inventory.scanouts[i];
        if (scanout->enabled && scanout->width != 0U &&
            scanout->height != 0U) ++enabled_count;
    }
    active_scanout_count = enabled_count;
    serial_write_hex(enabled_count);
    serial_write("/");
    serial_write_hex(selected_scanout_id);
    serial_write("\r\n");
    return have_enabled;
}

static bool gpu_compute_display_extent(uint64_t preferred_width,
                                      uint64_t preferred_height,
                                      uint64_t *extent_width,
                                      uint64_t *extent_height) {
    if (extent_width == NULL || extent_height == NULL ||
        preferred_width == 0U || preferred_height == 0U) return false;

    uint64_t rightmost = 0U;
    uint64_t bottommost = 0U;
    uint32_t active_scanouts = 0U;
    for (uint32_t i = 0U; i < display_inventory.scanout_count; ++i) {
        const struct nexus_virtio_gpu_scanout_info *scanout =
            &display_inventory.scanouts[i];
        if (!scanout->enabled || scanout->width == 0U ||
            scanout->height == 0U) continue;
        const uint64_t right = (uint64_t)scanout->x + scanout->width;
        const uint64_t bottom = (uint64_t)scanout->y + scanout->height;
        if (right > rightmost) rightmost = right;
        if (bottom > bottommost) bottommost = bottom;
        ++active_scanouts;
    }

    if (active_scanouts == 0U) {
        *extent_width = preferred_width;
        *extent_height = preferred_height;
        return true;
    }

    /* Scanout rectangles are expressed in the common resource coordinate
     * space. Keep the advertised host positions to build an extended desktop;
     * identical/overlapping rectangles continue to mirror the same pixels.
     */
    if (rightmost < preferred_width) rightmost = preferred_width;
    if (bottommost < preferred_height) bottommost = preferred_height;
    if (rightmost == 0U || bottommost == 0U ||
        rightmost > 16384U || bottommost > 16384U ||
        rightmost > UINT64_MAX / 4U ||
        bottommost > UINT64_MAX / (rightmost * 4U) ||
        rightmost * bottommost * 4U > UINT32_MAX) return false;
    *extent_width = rightmost;
    *extent_height = bottommost;
    return true;
}

static bool gpu_create_resource(void) {
    const struct virtio_gpu_create_2d create = {
        .header = make_header(VIRTIO_GPU_CMD_RESOURCE_CREATE_2D),
        .resource_id = VIRTIO_GPU_RESOURCE_ID,
        .format = VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM,
        .width = (uint32_t)width_pixels,
        .height = (uint32_t)height_pixels
    };
    if (!submit_command(&create, sizeof(create))) return false;

    const struct virtio_gpu_attach_backing backing = {
        .header = make_header(VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING),
        .resource_id = VIRTIO_GPU_RESOURCE_ID,
        .entry_count = 1U,
        .entry = {
            .address = framebuffer_physical,
            .length = (uint32_t)(pitch_bytes * height_pixels),
            .padding = 0U
        }
    };
    if (!submit_command(&backing, sizeof(backing))) return false;

    bool attached_scanout = false;
    if (display_inventory.valid) {
        for (uint32_t i = 0U; i < display_inventory.scanout_count; ++i) {
            const struct nexus_virtio_gpu_scanout_info *scanout =
                &display_inventory.scanouts[i];
            if (!scanout->enabled || scanout->width == 0U ||
                scanout->height == 0U) continue;
            const struct virtio_gpu_set_scanout set = {
                .header = make_header(VIRTIO_GPU_CMD_SET_SCANOUT),
                .rectangle = {
                    scanout->x, scanout->y,
                    scanout->width, scanout->height
                },
                .scanout_id = i,
                .resource_id = VIRTIO_GPU_RESOURCE_ID
            };
            if (!submit_command(&set, sizeof(set))) return false;
            attached_scanout = true;
        }
    }

    if (!attached_scanout && display_inventory.valid) {
        /* A valid device-reported inventory with no active output must not
         * silently bind scanout 0 and turn on a disconnected monitor.
         */
        return false;
    }

    if (!attached_scanout) {
        const struct virtio_gpu_set_scanout set = {
            .header = make_header(VIRTIO_GPU_CMD_SET_SCANOUT),
            .rectangle = {0U, 0U, (uint32_t)width_pixels,
                          (uint32_t)height_pixels},
            .scanout_id = selected_scanout_id,
            .resource_id = VIRTIO_GPU_RESOURCE_ID
        };
        if (!submit_command(&set, sizeof(set))) return false;
    }
    return true;
}

bool virtio_gpu_start(uint64_t width, uint64_t height,
                      const struct nexus_graphics_surface *firmware_surface,
                      struct nexus_graphics_surface *render_surface) {
    active = false;
    virgl_feature_negotiated = false;
    virgl_context_created = false;
    virgl_command_submission_ready = false;
    virgl_smoke_test_in_progress = false;
    virgl_capset_id = 0U;
    virgl_capset_max_version = 0U;
    virgl_capset_max_size = 0U;
    virgl_next_fence = 1U;
    virgl_last_submitted_fence = 0U;
    virgl_last_completed_fence = 0U;
    virgl_failed_submissions = 0U;
    gfxstream_capset_available = false;
    gfxstream_capset_max_version = 0U;
    gfxstream_capset_max_size = 0U;
    venus_capset_available = false;
    venus_capset_max_version = 0U;
    venus_capset_max_size = 0U;
    selected_scanout_id = VIRTIO_GPU_SCANOUT_ID;
    active_scanout_count = 0U;
    for (uint32_t i = 0U; i < NEXUS_VIRTIO_GPU_MAX_SCANOUTS; ++i) {
        original_scanout_x[i] = 0U;
        original_scanout_y[i] = 0U;
        original_scanout_width[i] = 0U;
        original_scanout_height[i] = 0U;
        current_scanout_rect_width[i] = 0U;
        current_scanout_rect_height[i] = 0U;
    }
    device_scanout_count = 0U;
    device_capset_count = 0U;
    display_inventory = (struct nexus_virtio_gpu_display_info){0};
    next_3d_resource_id = VIRTIO_GPU_RESOURCE_ID + 1U;
    tracked_resource_count = 0U;
    tracked_resource_total_created = 0U;
    virgl_clear_commands_fenced = 0U;
    virgl_last_clear_resource_id = 0U;
    for (size_t i = 0U; i < VIRTIO_GPU_MAX_3D_RESOURCES; ++i)
        tracked_resources[i] = (struct virtio_gpu_tracked_resource){0};
    gpu_set_virtio_3d_submission_ready(false, 0U);

    if (firmware_surface == NULL || render_surface == NULL ||
        width == 0U || height == 0U ||
        width > 4096U || height > 2160U ||
        width > UINT64_MAX / 4U || height > UINT64_MAX / (width * 4U) ||
        firmware_surface->bits_per_pixel != 32U ||
        firmware_surface->red_mask_size != 8U ||
        firmware_surface->red_mask_shift != 16U ||
        firmware_surface->green_mask_size != 8U ||
        firmware_surface->green_mask_shift != 8U ||
        firmware_surface->blue_mask_size != 8U ||
        firmware_surface->blue_mask_shift != 0U) return false;

    const struct nexus_pci_device *pci = find_virtio_gpu();
    if (pci == NULL) {
        serial_write("VIRTIO GPU: modern PCI display device not present; using firmware framebuffer\r\n");
        return false;
    }

    const uint32_t optional_gpu_features =
        (1U << VIRTIO_GPU_F_VIRGL) | (1U << VIRTIO_GPU_F_EDID) |
        (1U << VIRTIO_GPU_F_CONTEXT_INIT);
    if (!virtio_pci_open(pci, 0U, optional_gpu_features, &transport)) {
        serial_write("VIRTIO GPU: modern PCI capability negotiation unavailable\r\n");
        return false;
    }
    gpu_read_device_configuration();
    if (!virtio_pci_queue_init(&transport, &control_queue,
                               VIRTIO_GPU_QUEUE_CONTROL,
                               VIRTIO_GPU_QUEUE_SIZE)) {
        virtio_pci_fail(&transport);
        serial_write("VIRTIO GPU: unable to initialize control queue\r\n");
        return false;
    }
    if (!virtio_pci_finish(&transport)) return false;

    /* Allocate the command queue before querying outputs; all later
     * framebuffer dimensions are derived from the device's scanout rectangles.
     */
    command_pages = VIRTIO_GPU_COMMAND_POOL_PAGES;
    if (!memory_alloc_contiguous_pages(command_pages, 0x100000000ULL,
                                       &command_physical)) {
        virtio_pci_fail(&transport);
        serial_write("VIRTIO GPU: command DMA pool allocation failed\r\n");
        return false;
    }
    command_memory =
        (volatile uint8_t *)memory_phys_to_virt(command_physical);
    if (command_memory == NULL) {
        (void)memory_free_contiguous_pages(command_physical, command_pages);
        command_physical = 0U;
        command_pages = 0U;
        virtio_pci_fail(&transport);
        return false;
    }
    serial_write("VIRTIO GPU: command pool physical/pages=");
    serial_write_hex(command_physical);
    serial_write("/");
    serial_write_hex(command_pages);
    serial_write("\r\n");
    zero_bytes(command_memory,
               VIRTIO_GPU_RESPONSE_OFFSET + VIRTIO_GPU_RESPONSE_CAPACITY);

    active = true;
    (void)gpu_query_display_info(width, height);
    uint64_t desktop_width = width;
    uint64_t desktop_height = height;
    if (!gpu_compute_display_extent(width, height,
                                    &desktop_width, &desktop_height)) {
        active = false;
        virtio_pci_fail(&transport);
        serial_write("VIRTIO GPU: freeing command pool physical/pages=");
        serial_write_hex(command_physical);
        serial_write("/");
        serial_write_hex(command_pages);
        serial_write("\r\n");
        (void)memory_free_contiguous_pages(command_physical, command_pages);
        command_physical = 0U;
        command_pages = 0U;
        command_memory = NULL;
        serial_write("VIRTIO GPU: combined scanout dimensions exceed safe framebuffer bounds\r\n");
        return false;
    }

    width_pixels = desktop_width;
    height_pixels = desktop_height;
    pitch_bytes = desktop_width * 4U;
    const uint64_t total_bytes = pitch_bytes * desktop_height;
    framebuffer_pages = (total_bytes + NEXUS_PAGE_SIZE - 1U) /
                        NEXUS_PAGE_SIZE;
    if (total_bytes > UINT32_MAX || framebuffer_pages == 0U ||
        !memory_alloc_contiguous_pages(framebuffer_pages, 0x100000000ULL,
                                       &framebuffer_physical)) {
        active = false;
        virtio_pci_fail(&transport);
        (void)memory_free_contiguous_pages(command_physical, command_pages);
        command_physical = 0U;
        command_pages = 0U;
        command_memory = NULL;
        serial_write("VIRTIO GPU: contiguous extended-desktop framebuffer allocation failed\r\n");
        return false;
    }
    framebuffer_memory =
        (volatile uint8_t *)memory_phys_to_virt(framebuffer_physical);
    if (framebuffer_memory == NULL) {
        serial_write("VIRTIO GPU: freeing framebuffer physical/pages=");
        serial_write_hex(framebuffer_physical);
        serial_write("/");
        serial_write_hex(framebuffer_pages);
        serial_write("\r\n");
        (void)memory_free_contiguous_pages(framebuffer_physical,
                                           framebuffer_pages);
        framebuffer_pages = 0U;
        (void)memory_free_contiguous_pages(command_physical, command_pages);
        command_physical = 0U;
        command_pages = 0U;
        command_memory = NULL;
        active = false;
        virtio_pci_fail(&transport);
        return false;
    }
    serial_write("VIRTIO GPU: framebuffer physical/pages/bytes=");
    serial_write_hex(framebuffer_physical);
    serial_write("/");
    serial_write_hex(framebuffer_pages);
    serial_write("/");
    serial_write_hex(total_bytes);
    serial_write("\r\n");
    for (uint64_t i = 0U; i < framebuffer_pages * NEXUS_PAGE_SIZE; ++i)
        framebuffer_memory[i] = 0U;

    if (!gpu_create_resource()) {
        active = false;
        virtio_pci_fail(&transport);
        (void)memory_free_contiguous_pages(command_physical, command_pages);
        command_physical = 0U;
        command_pages = 0U;
        command_memory = NULL;
        (void)memory_free_contiguous_pages(framebuffer_physical,
                                           framebuffer_pages);
        framebuffer_pages = 0U;
        framebuffer_physical = 0U;
        framebuffer_memory = NULL;
        serial_write("VIRTIO GPU: unable to attach the shared desktop resource to every scanout\r\n");
        return false;
    }

    *render_surface = *firmware_surface;
    render_surface->address = framebuffer_memory;
    render_surface->width = width_pixels;
    render_surface->height = height_pixels;
    render_surface->pitch = pitch_bytes;
    serial_write("VIRTIO GPU: shared desktop framebuffer attached to discovered scanouts\r\n");
    (void)gpu_virgl_start();
    return true;
}

bool virtio_gpu_present_regions(
    const struct nexus_graphics_damage *regions, size_t count) {
    if (!active || regions == NULL || count == 0U ||
        count > NEXUS_GRAPHICS_MAX_DAMAGE_REGIONS) return false;

    uint64_t union_left = width_pixels;
    uint64_t union_top = height_pixels;
    uint64_t union_right = 0U;
    uint64_t union_bottom = 0U;
    bool transferred = false;

    /* Upload every dirty rectangle first. RESOURCE_FLUSH is deliberately
     * deferred until all transfers are complete, avoiding one synchronous
     * control-queue round trip per rectangle.
     */
    for (size_t i = 0U; i < count; ++i) {
        uint64_t x = regions[i].x;
        uint64_t y = regions[i].y;
        uint64_t width = regions[i].width;
        uint64_t height = regions[i].height;
        if (width == 0U || height == 0U ||
            x >= width_pixels || y >= height_pixels) continue;
        if (width > width_pixels - x) width = width_pixels - x;
        if (height > height_pixels - y) height = height_pixels - y;
        if (width == 0U || height == 0U ||
            x > UINT32_MAX || y > UINT32_MAX ||
            width > UINT32_MAX || height > UINT32_MAX ||
            y > UINT64_MAX / pitch_bytes ||
            x > (UINT64_MAX - y * pitch_bytes) / 4U) return false;

        const struct virtio_gpu_transfer transfer = {
            .header = make_header(VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D),
            .rectangle = {(uint32_t)x, (uint32_t)y,
                          (uint32_t)width, (uint32_t)height},
            .offset = y * pitch_bytes + x * 4U,
            .resource_id = VIRTIO_GPU_RESOURCE_ID,
            .padding = 0U
        };
        if (!submit_command(&transfer, sizeof(transfer))) return false;

        const uint64_t right = x + width;
        const uint64_t bottom = y + height;
        if (x < union_left) union_left = x;
        if (y < union_top) union_top = y;
        if (right > union_right) union_right = right;
        if (bottom > union_bottom) union_bottom = bottom;
        transferred = true;
    }

    if (!transferred) return false;
    const struct virtio_gpu_flush flush = {
        .header = make_header(VIRTIO_GPU_CMD_RESOURCE_FLUSH),
        .rectangle = {
            (uint32_t)union_left, (uint32_t)union_top,
            (uint32_t)(union_right - union_left),
            (uint32_t)(union_bottom - union_top)
        },
        .resource_id = VIRTIO_GPU_RESOURCE_ID,
        .padding = 0U
    };
    return submit_command(&flush, sizeof(flush));
}

bool virtio_gpu_present_region(uint64_t x, uint64_t y,
                               uint64_t width, uint64_t height) {
    const struct nexus_graphics_damage region = {x, y, width, height};
    return virtio_gpu_present_regions(&region, 1U);
}

bool virtio_gpu_present(void) {
    return virtio_gpu_present_region(0U, 0U, width_pixels, height_pixels);
}


bool virtio_gpu_3d_submit(const void *stream, size_t stream_length,
                          uint64_t *completed_fence) {
    if (!active || !virgl_context_created ||
        (!virgl_command_submission_ready && !virgl_smoke_test_in_progress) ||
        stream == NULL || stream_length == 0U || (stream_length & 3U) != 0U ||
        stream_length > VIRTIO_GPU_COMMAND_BYTES -
                        sizeof(struct virtio_gpu_submit_3d) ||
        command_memory == NULL) return false;

    gpu_command_queue_lock();
    if (!active || !virgl_context_created ||
        (!virgl_command_submission_ready && !virgl_smoke_test_in_progress) ||
        virgl_next_fence == UINT64_MAX) {
        gpu_command_queue_unlock();
        return false;
    }
    const uint64_t fence = virgl_next_fence++;
    const struct virtio_gpu_submit_3d submit = {
        .header = {
            .type = VIRTIO_GPU_CMD_SUBMIT_3D,
            .flags = VIRTIO_GPU_FLAG_FENCE,
            .fence_id = fence,
            .context_id = VIRTIO_GPU_CONTEXT_ID,
            .padding = 0U
        },
        .size = (uint32_t)stream_length,
        .padding = 0U
    };
    const size_t request_length = sizeof(submit) + stream_length;
    zero_bytes(command_memory, request_length);
    copy_bytes(command_memory, (const uint8_t *)&submit, sizeof(submit));
    copy_bytes(command_memory + sizeof(submit),
               (const uint8_t *)stream, stream_length);
    zero_bytes(command_memory + VIRTIO_GPU_RESPONSE_OFFSET,
               VIRTIO_GPU_RESPONSE_CAPACITY);
    virgl_last_submitted_fence = fence;

    uint32_t response_length = 0U;
    if (!virtio_pci_queue_submit_pair(
            &control_queue, command_physical, (uint32_t)request_length,
            command_physical + VIRTIO_GPU_RESPONSE_OFFSET,
            VIRTIO_GPU_RESPONSE_CAPACITY, VIRTIO_GPU_COMMAND_TIMEOUT,
            &response_length) ||
        response_length < sizeof(struct virtio_gpu_header)) {
        if (virgl_failed_submissions != UINT32_MAX)
            ++virgl_failed_submissions;
        virgl_command_submission_ready = false;
        gpu_set_virtio_3d_submission_ready(false, 0U);
        gpu_command_queue_unlock();
        return false;
    }

    const volatile uint8_t *response =
        command_memory + VIRTIO_GPU_RESPONSE_OFFSET;
    const uint32_t response_type = read_le32(response);
    const uint32_t response_flags = read_le32(response + 4U);
    const uint64_t response_fence = read_le64(response + 8U);
    if (response_type != VIRTIO_GPU_RESP_OK_NODATA ||
        (response_flags & VIRTIO_GPU_FLAG_FENCE) == 0U ||
        response_fence != fence) {
        if (virgl_failed_submissions != UINT32_MAX)
            ++virgl_failed_submissions;
        serial_write("VIRTIO GPU: 3D submission response/fence mismatch type/fence=");
        serial_write_hex(response_type);
        serial_write("/");
        serial_write_hex(response_fence);
        serial_write("\r\n");
        virgl_command_submission_ready = false;
        gpu_set_virtio_3d_submission_ready(false, 0U);
        gpu_command_queue_unlock();
        return false;
    }

    virgl_last_completed_fence = response_fence;
    if (completed_fence != NULL) *completed_fence = response_fence;
    gpu_command_queue_unlock();
    return true;
}

static size_t gpu_find_tracked_resource(uint32_t resource_id) {
    for (size_t i = 0U; i < VIRTIO_GPU_MAX_3D_RESOURCES; ++i)
        if (tracked_resources[i].allocated &&
            tracked_resources[i].resource_id == resource_id) return i;
    return VIRTIO_GPU_MAX_3D_RESOURCES;
}

static bool gpu_resource_unref(uint32_t resource_id) {
    const struct virtio_gpu_resource_unref request = {
        .header = make_header(VIRTIO_GPU_CMD_RESOURCE_UNREF),
        .resource_id = resource_id,
        .padding = 0U
    };
    return submit_command(&request, sizeof(request));
}

bool virtio_gpu_3d_resource_create(
    const struct nexus_virtio_gpu_3d_resource_desc *description,
    uint32_t *resource_id) {
    if (description == NULL || resource_id == NULL ||
        !active || !virgl_context_created ||
        !virgl_command_submission_ready ||
        description->width == 0U || description->height == 0U ||
        description->depth == 0U || description->array_size == 0U ||
        description->width > VIRTIO_GPU_MAX_3D_DIMENSION ||
        description->height > VIRTIO_GPU_MAX_3D_DIMENSION ||
        description->depth > VIRTIO_GPU_MAX_3D_DIMENSION ||
        description->array_size > VIRTIO_GPU_MAX_3D_DIMENSION ||
        description->last_level > 15U) return false;

    gpu_resource_table_lock();
    size_t free_slot = VIRTIO_GPU_MAX_3D_RESOURCES;
    for (size_t i = 0U; i < VIRTIO_GPU_MAX_3D_RESOURCES; ++i) {
        if (!tracked_resources[i].allocated) {
            free_slot = i;
            break;
        }
    }
    if (free_slot == VIRTIO_GPU_MAX_3D_RESOURCES ||
        next_3d_resource_id == 0U ||
        next_3d_resource_id == UINT32_MAX) {
        gpu_resource_table_unlock();
        return false;
    }

    const uint32_t id = next_3d_resource_id++;
    const struct virtio_gpu_resource_create_3d create = {
        .header = make_header(VIRTIO_GPU_CMD_RESOURCE_CREATE_3D),
        .resource_id = id,
        .target = description->target,
        .format = description->format,
        .bind = description->bind,
        .width = description->width,
        .height = description->height,
        .depth = description->depth,
        .array_size = description->array_size,
        .last_level = description->last_level,
        .nr_samples = description->nr_samples,
        .flags = description->flags,
        .padding = 0U
    };
    if (!submit_command(&create, sizeof(create))) {
        gpu_resource_table_unlock();
        return false;
    }

    tracked_resources[free_slot] = (struct virtio_gpu_tracked_resource){
        .allocated = true,
        .attached = false,
        .resource_id = id,
        .description = *description
    };
    ++tracked_resource_count;
    if (tracked_resource_total_created != UINT32_MAX)
        ++tracked_resource_total_created;

    const struct virtio_gpu_ctx_resource attach = {
        .header = {
            .type = VIRTIO_GPU_CMD_CTX_ATTACH_RESOURCE,
            .flags = 0U,
            .fence_id = 0U,
            .context_id = VIRTIO_GPU_CONTEXT_ID,
            .padding = 0U
        },
        .resource_id = id,
        .padding = 0U
    };
    if (!submit_command(&attach, sizeof(attach))) {
        if (gpu_resource_unref(id)) {
            tracked_resources[free_slot] =
                (struct virtio_gpu_tracked_resource){0};
            --tracked_resource_count;
        }
        gpu_resource_table_unlock();
        return false;
    }
    tracked_resources[free_slot].attached = true;
    *resource_id = id;
    gpu_resource_table_unlock();
    return true;
}

static bool gpu_resource_destroy_locked(uint32_t resource_id) {
    const size_t slot = gpu_find_tracked_resource(resource_id);
    if (slot == VIRTIO_GPU_MAX_3D_RESOURCES) return false;

    struct virtio_gpu_tracked_resource *resource = &tracked_resources[slot];
    if (resource->attached) {
        const struct virtio_gpu_ctx_resource detach = {
            .header = {
                .type = VIRTIO_GPU_CMD_CTX_DETACH_RESOURCE,
                .flags = 0U,
                .fence_id = 0U,
                .context_id = VIRTIO_GPU_CONTEXT_ID,
                .padding = 0U
            },
            .resource_id = resource_id,
            .padding = 0U
        };
        if (!submit_command(&detach, sizeof(detach))) return false;
        resource->attached = false;
    }

    if (!gpu_resource_unref(resource_id)) return false;
    *resource = (struct virtio_gpu_tracked_resource){0};
    if (tracked_resource_count != 0U) --tracked_resource_count;
    return true;
}

bool virtio_gpu_3d_resource_destroy(uint32_t resource_id) {
    if (!active || !virgl_context_created ||
        resource_id <= VIRTIO_GPU_RESOURCE_ID) return false;
    gpu_resource_table_lock();
    const bool destroyed = gpu_resource_destroy_locked(resource_id);
    gpu_resource_table_unlock();
    return destroyed;
}

bool virtio_gpu_display_get_info(
    struct nexus_virtio_gpu_display_info *info) {
    if (info == NULL || !display_inventory.valid) return false;
    *info = display_inventory;
    return true;
}

static bool gpu_set_scanout_rectangle(uint32_t scanout_id,
                                      uint32_t x, uint32_t y,
                                      uint32_t width, uint32_t height) {
    const struct virtio_gpu_set_scanout set = {
        .header = make_header(VIRTIO_GPU_CMD_SET_SCANOUT),
        .rectangle = {x, y, width, height},
        .scanout_id = scanout_id,
        .resource_id = VIRTIO_GPU_RESOURCE_ID
    };
    return submit_command(&set, sizeof(set));
}

bool virtio_gpu_display_set_primary(uint32_t scanout_id) {
    if (!active || !display_inventory.valid ||
        scanout_id >= display_inventory.scanout_count ||
        !display_inventory.scanouts[scanout_id].enabled) return false;
    selected_scanout_id = scanout_id;
    display_inventory.selected_scanout = scanout_id;
    return true;
}

bool virtio_gpu_display_set_mode(uint32_t scanout_id,
                                 uint32_t width, uint32_t height) {
    if (!active || !display_inventory.valid || active_scanout_count != 1U ||
        scanout_id >= display_inventory.scanout_count ||
        !display_inventory.scanouts[scanout_id].enabled ||
        width == 0U || height == 0U ||
        (uint64_t)width > width_pixels ||
        (uint64_t)height > height_pixels) return false;

    const struct nexus_virtio_gpu_scanout_info *scanout =
        &display_inventory.scanouts[scanout_id];
    const uint32_t x = scanout->x;
    const uint32_t y = scanout->y;
    if ((uint64_t)x + width > width_pixels ||
        (uint64_t)y + height > height_pixels ||
        !gpu_set_scanout_rectangle(scanout_id, x, y, width, height))
        return false;

    display_inventory.scanouts[scanout_id].width = width;
    display_inventory.scanouts[scanout_id].height = height;
    current_scanout_rect_width[scanout_id] = width;
    current_scanout_rect_height[scanout_id] = height;
    return true;
}

bool virtio_gpu_display_verify_mode(uint32_t scanout_id,
                                    uint32_t width, uint32_t height) {
    if (!active || !display_inventory.valid ||
        scanout_id >= display_inventory.scanout_count ||
        width == 0U || height == 0U) return false;

    const struct virtio_gpu_header request =
        make_header(VIRTIO_GPU_CMD_GET_DISPLAY_INFO);
    uint8_t response[sizeof(struct virtio_gpu_resp_display_info)];
    uint32_t response_type = 0U, response_length = 0U;
    if (!submit_command_raw(&request, sizeof(request),
                            &response_type, &response_length,
                            response, sizeof(response)) ||
        response_type != VIRTIO_GPU_RESP_OK_DISPLAY_INFO ||
        response_length < sizeof(struct virtio_gpu_resp_display_info))
        return false;

    const size_t offset = sizeof(struct virtio_gpu_header) +
        (size_t)scanout_id * sizeof(struct virtio_gpu_display_one);
    if (scanout_id >= device_scanout_count ||
        offset + sizeof(struct virtio_gpu_display_one) > response_length)
        return false;

    const bool verified =
        read_le32(response + offset + 16U) != 0U &&
        read_le32(response + offset + 8U) == width &&
        read_le32(response + offset + 12U) == height;
    if (!verified) return false;

    display_inventory.scanouts[scanout_id].width = width;
    display_inventory.scanouts[scanout_id].height = height;
    current_scanout_rect_width[scanout_id] = width;
    current_scanout_rect_height[scanout_id] = height;
    return true;
}

bool virtio_gpu_display_set_topology(uint32_t topology) {
    if (!active || !display_inventory.valid || active_scanout_count < 2U ||
        (topology != NEXUS_VIRTIO_GPU_TOPOLOGY_EXTENDED &&
         topology != NEXUS_VIRTIO_GPU_TOPOLOGY_MIRRORED)) return false;

    uint32_t mirror_width = UINT32_MAX;
    uint32_t mirror_height = UINT32_MAX;
    for (uint32_t i = 0U; i < display_inventory.scanout_count; ++i) {
        const struct nexus_virtio_gpu_scanout_info *scanout =
            &display_inventory.scanouts[i];
        if (!scanout->enabled || original_scanout_width[i] == 0U ||
            original_scanout_height[i] == 0U) continue;
        if (original_scanout_width[i] < mirror_width)
            mirror_width = original_scanout_width[i];
        if (original_scanout_height[i] < mirror_height)
            mirror_height = original_scanout_height[i];
    }
    if (topology == NEXUS_VIRTIO_GPU_TOPOLOGY_MIRRORED &&
        (mirror_width == UINT32_MAX || mirror_height == UINT32_MAX ||
         mirror_width == 0U || mirror_height == 0U)) return false;

    /* Do not claim "extended" if the host's saved output rectangles overlap.
     * The backing resource was sized from these positions during startup, so
     * inventing new coordinates here would exceed its allocated extent.
     */
    if (topology == NEXUS_VIRTIO_GPU_TOPOLOGY_EXTENDED) {
        for (uint32_t i = 0U; i < display_inventory.scanout_count; ++i) {
            const struct nexus_virtio_gpu_scanout_info *a =
                &display_inventory.scanouts[i];
            if (!a->enabled || a->width == 0U || a->height == 0U) continue;
            for (uint32_t j = i + 1U;
                 j < display_inventory.scanout_count; ++j) {
                const struct nexus_virtio_gpu_scanout_info *b =
                    &display_inventory.scanouts[j];
                if (!b->enabled || b->width == 0U || b->height == 0U)
                    continue;
                const uint64_t ar = (uint64_t)original_scanout_x[i] +
                                    original_scanout_width[i];
                const uint64_t ab = (uint64_t)original_scanout_y[i] +
                                    original_scanout_height[i];
                const uint64_t br = (uint64_t)original_scanout_x[j] +
                                    original_scanout_width[j];
                const uint64_t bb = (uint64_t)original_scanout_y[j] +
                                    original_scanout_height[j];
                const bool overlap =
                    original_scanout_x[i] < br &&
                    original_scanout_x[j] < ar &&
                    original_scanout_y[i] < bb &&
                    original_scanout_y[j] < ab;
                if (overlap) return false;
            }
        }
    }

    struct nexus_virtio_gpu_scanout_info previous[
        NEXUS_VIRTIO_GPU_MAX_SCANOUTS];
    uint32_t previous_rect_width[NEXUS_VIRTIO_GPU_MAX_SCANOUTS];
    uint32_t previous_rect_height[NEXUS_VIRTIO_GPU_MAX_SCANOUTS];
    for (uint32_t i = 0U; i < display_inventory.scanout_count; ++i) {
        previous[i] = display_inventory.scanouts[i];
        previous_rect_width[i] = current_scanout_rect_width[i];
        previous_rect_height[i] = current_scanout_rect_height[i];
    }

    for (uint32_t i = 0U; i < display_inventory.scanout_count; ++i) {
        const struct nexus_virtio_gpu_scanout_info *scanout =
            &display_inventory.scanouts[i];
        if (!scanout->enabled || scanout->width == 0U ||
            scanout->height == 0U) continue;

        const uint32_t x = topology == NEXUS_VIRTIO_GPU_TOPOLOGY_MIRRORED
            ? 0U : original_scanout_x[i];
        const uint32_t y = topology == NEXUS_VIRTIO_GPU_TOPOLOGY_MIRRORED
            ? 0U : original_scanout_y[i];
        const uint32_t width =
            topology == NEXUS_VIRTIO_GPU_TOPOLOGY_MIRRORED
                ? mirror_width : original_scanout_width[i];
        const uint32_t height =
            topology == NEXUS_VIRTIO_GPU_TOPOLOGY_MIRRORED
                ? mirror_height : original_scanout_height[i];
        if (width == 0U || height == 0U ||
            (uint64_t)x + width > width_pixels ||
            (uint64_t)y + height > height_pixels ||
            !gpu_set_scanout_rectangle(i, x, y, width, height)) {
            /* A lost error reply is ambiguous: restore the failed output too,
             * because it may have accepted SET_SCANOUT before timing out.
             */
            bool rollback_ok = true;
            for (uint32_t j = 0U; j <= i; ++j) {
                if (!previous[j].enabled || previous_rect_width[j] == 0U ||
                    previous_rect_height[j] == 0U) continue;
                if (!gpu_set_scanout_rectangle(
                        j, previous[j].x, previous[j].y,
                        previous_rect_width[j], previous_rect_height[j]))
                    rollback_ok = false;
            }
            for (uint32_t j = 0U; j < display_inventory.scanout_count; ++j) {
                display_inventory.scanouts[j] = previous[j];
                current_scanout_rect_width[j] = previous_rect_width[j];
                current_scanout_rect_height[j] = previous_rect_height[j];
            }
            if (!rollback_ok) {
                serial_write("VIRTIO GPU: scanout topology rollback failed; disabling display command path\r\n");
                display_inventory.valid = false;
                active = false;
                virtio_pci_fail(&transport);
            }
            return false;
        }
        display_inventory.scanouts[i].x = x;
        display_inventory.scanouts[i].y = y;
        display_inventory.scanouts[i].width = width;
        display_inventory.scanouts[i].height = height;
        current_scanout_rect_width[i] = width;
        current_scanout_rect_height[i] = height;
    }
    return true;
}

bool virtio_gpu_display_get_edid(uint32_t scanout_id,
                                 uint8_t *edid, size_t edid_capacity,
                                 size_t *edid_length) {
    if (!active || edid == NULL || edid_length == NULL ||
        edid_capacity < 128U ||
        (transport.features & ((uint64_t)1U << VIRTIO_GPU_F_EDID)) == 0U ||
        scanout_id >= device_scanout_count) return false;

    const struct virtio_gpu_get_edid request = {
        .header = make_header(VIRTIO_GPU_CMD_GET_EDID),
        .scanout = scanout_id,
        .padding = 0U
    };
    uint8_t response[sizeof(struct virtio_gpu_resp_edid)];
    uint32_t response_type = 0U, response_length = 0U;
    if (!submit_command_raw(&request, sizeof(request),
                            &response_type, &response_length,
                            response, sizeof(response)) ||
        response_type != VIRTIO_GPU_RESP_OK_EDID ||
        response_length < offsetof(struct virtio_gpu_resp_edid, edid))
        return false;

    const uint32_t size = read_le32(
        (const volatile uint8_t *)response +
        offsetof(struct virtio_gpu_resp_edid, size));
    if (size < 128U || size > sizeof(((struct virtio_gpu_resp_edid *)0)->edid) ||
        (size % 128U) != 0U ||
        size > response_length -
            offsetof(struct virtio_gpu_resp_edid, edid) ||
        size > edid_capacity) return false;

    for (uint32_t i = 0U; i < size; ++i)
        edid[i] = response[offsetof(struct virtio_gpu_resp_edid, edid) + i];
    *edid_length = size;
    return true;
}

bool virtio_gpu_3d_clear_rgba32(uint32_t resource_id,
                               const uint32_t rgba[4],
                               uint64_t *completed_fence) {
    if (resource_id <= VIRTIO_GPU_RESOURCE_ID || rgba == NULL ||
        !active || !virgl_context_created ||
        !virgl_command_submission_ready) return false;

    gpu_resource_table_lock();
    const size_t slot = gpu_find_tracked_resource(resource_id);
    if (slot == VIRTIO_GPU_MAX_3D_RESOURCES) {
        gpu_resource_table_unlock();
        return false;
    }
    const struct virtio_gpu_tracked_resource *resource =
        &tracked_resources[slot];
    const struct nexus_virtio_gpu_3d_resource_desc *description =
        &resource->description;
    if (!resource->attached ||
        description->target != NEXUS_VIRGL_PIPE_TEXTURE_2D ||
        (description->bind & NEXUS_VIRGL_PIPE_BIND_RENDER_TARGET) == 0U ||
        description->width == 0U || description->height == 0U ||
        description->depth != 1U || description->array_size != 1U ||
        description->last_level != 0U ||
        description->nr_samples > 1U) {
        gpu_resource_table_unlock();
        return false;
    }

    uint32_t stream[NEXUS_VIRGL_CLEAR_SEQUENCE_DWORDS];
    size_t stream_dwords = 0U;
    if (!nexus_virgl_encode_clear_rgba32(
            stream, NEXUS_VIRGL_CLEAR_SEQUENCE_DWORDS,
            resource_id, resource_id, description->format,
            rgba, &stream_dwords)) {
        gpu_resource_table_unlock();
        return false;
    }

    uint64_t fence = 0U;
    const bool completed = virtio_gpu_3d_submit(
        stream, stream_dwords * sizeof(stream[0]), &fence);
    if (completed) {
        if (virgl_clear_commands_fenced != UINT32_MAX)
            ++virgl_clear_commands_fenced;
        virgl_last_clear_resource_id = resource_id;
        if (completed_fence != NULL) *completed_fence = fence;
    }
    gpu_resource_table_unlock();
    return completed;
}


static void gpu_virgl_renderer_lock(void) {
    while (__atomic_test_and_set(&virgl_2d_renderer_lock, __ATOMIC_ACQUIRE)) {
        __asm__ volatile ("pause" : : : "memory");
    }
}

static void gpu_virgl_renderer_unlock(void) {
    __atomic_clear(&virgl_2d_renderer_lock, __ATOMIC_RELEASE);
}

/* IEEE-754 binary32 representations of channel/255, generated at
 * build-authoring time. The kernel has SSE disabled, so no float operation
 * is permitted in the Virgl command encoder.
 */
static const uint32_t gpu_virgl_unorm8_float_bits[256] = {
    0x00000000U, 0x3B808081U, 0x3C008081U, 0x3C40C0C1U, 0x3C808081U, 0x3CA0A0A1U, 0x3CC0C0C1U, 0x3CE0E0E1U,
    0x3D008081U, 0x3D109091U, 0x3D20A0A1U, 0x3D30B0B1U, 0x3D40C0C1U, 0x3D50D0D1U, 0x3D60E0E1U, 0x3D70F0F1U,
    0x3D808081U, 0x3D888889U, 0x3D909091U, 0x3D989899U, 0x3DA0A0A1U, 0x3DA8A8A9U, 0x3DB0B0B1U, 0x3DB8B8B9U,
    0x3DC0C0C1U, 0x3DC8C8C9U, 0x3DD0D0D1U, 0x3DD8D8D9U, 0x3DE0E0E1U, 0x3DE8E8E9U, 0x3DF0F0F1U, 0x3DF8F8F9U,
    0x3E008081U, 0x3E048485U, 0x3E088889U, 0x3E0C8C8DU, 0x3E109091U, 0x3E149495U, 0x3E189899U, 0x3E1C9C9DU,
    0x3E20A0A1U, 0x3E24A4A5U, 0x3E28A8A9U, 0x3E2CACADU, 0x3E30B0B1U, 0x3E34B4B5U, 0x3E38B8B9U, 0x3E3CBCBDU,
    0x3E40C0C1U, 0x3E44C4C5U, 0x3E48C8C9U, 0x3E4CCCCDU, 0x3E50D0D1U, 0x3E54D4D5U, 0x3E58D8D9U, 0x3E5CDCDDU,
    0x3E60E0E1U, 0x3E64E4E5U, 0x3E68E8E9U, 0x3E6CECEDU, 0x3E70F0F1U, 0x3E74F4F5U, 0x3E78F8F9U, 0x3E7CFCFDU,
    0x3E808081U, 0x3E828283U, 0x3E848485U, 0x3E868687U, 0x3E888889U, 0x3E8A8A8BU, 0x3E8C8C8DU, 0x3E8E8E8FU,
    0x3E909091U, 0x3E929293U, 0x3E949495U, 0x3E969697U, 0x3E989899U, 0x3E9A9A9BU, 0x3E9C9C9DU, 0x3E9E9E9FU,
    0x3EA0A0A1U, 0x3EA2A2A3U, 0x3EA4A4A5U, 0x3EA6A6A7U, 0x3EA8A8A9U, 0x3EAAAAABU, 0x3EACACADU, 0x3EAEAEAFU,
    0x3EB0B0B1U, 0x3EB2B2B3U, 0x3EB4B4B5U, 0x3EB6B6B7U, 0x3EB8B8B9U, 0x3EBABABBU, 0x3EBCBCBDU, 0x3EBEBEBFU,
    0x3EC0C0C1U, 0x3EC2C2C3U, 0x3EC4C4C5U, 0x3EC6C6C7U, 0x3EC8C8C9U, 0x3ECACACBU, 0x3ECCCCCDU, 0x3ECECECFU,
    0x3ED0D0D1U, 0x3ED2D2D3U, 0x3ED4D4D5U, 0x3ED6D6D7U, 0x3ED8D8D9U, 0x3EDADADBU, 0x3EDCDCDDU, 0x3EDEDEDFU,
    0x3EE0E0E1U, 0x3EE2E2E3U, 0x3EE4E4E5U, 0x3EE6E6E7U, 0x3EE8E8E9U, 0x3EEAEAEBU, 0x3EECECEDU, 0x3EEEEEEFU,
    0x3EF0F0F1U, 0x3EF2F2F3U, 0x3EF4F4F5U, 0x3EF6F6F7U, 0x3EF8F8F9U, 0x3EFAFAFBU, 0x3EFCFCFDU, 0x3EFEFEFFU,
    0x3F008081U, 0x3F018182U, 0x3F028283U, 0x3F038384U, 0x3F048485U, 0x3F058586U, 0x3F068687U, 0x3F078788U,
    0x3F088889U, 0x3F09898AU, 0x3F0A8A8BU, 0x3F0B8B8CU, 0x3F0C8C8DU, 0x3F0D8D8EU, 0x3F0E8E8FU, 0x3F0F8F90U,
    0x3F109091U, 0x3F119192U, 0x3F129293U, 0x3F139394U, 0x3F149495U, 0x3F159596U, 0x3F169697U, 0x3F179798U,
    0x3F189899U, 0x3F19999AU, 0x3F1A9A9BU, 0x3F1B9B9CU, 0x3F1C9C9DU, 0x3F1D9D9EU, 0x3F1E9E9FU, 0x3F1F9FA0U,
    0x3F20A0A1U, 0x3F21A1A2U, 0x3F22A2A3U, 0x3F23A3A4U, 0x3F24A4A5U, 0x3F25A5A6U, 0x3F26A6A7U, 0x3F27A7A8U,
    0x3F28A8A9U, 0x3F29A9AAU, 0x3F2AAAABU, 0x3F2BABACU, 0x3F2CACADU, 0x3F2DADAEU, 0x3F2EAEAFU, 0x3F2FAFB0U,
    0x3F30B0B1U, 0x3F31B1B2U, 0x3F32B2B3U, 0x3F33B3B4U, 0x3F34B4B5U, 0x3F35B5B6U, 0x3F36B6B7U, 0x3F37B7B8U,
    0x3F38B8B9U, 0x3F39B9BAU, 0x3F3ABABBU, 0x3F3BBBBCU, 0x3F3CBCBDU, 0x3F3DBDBEU, 0x3F3EBEBFU, 0x3F3FBFC0U,
    0x3F40C0C1U, 0x3F41C1C2U, 0x3F42C2C3U, 0x3F43C3C4U, 0x3F44C4C5U, 0x3F45C5C6U, 0x3F46C6C7U, 0x3F47C7C8U,
    0x3F48C8C9U, 0x3F49C9CAU, 0x3F4ACACBU, 0x3F4BCBCCU, 0x3F4CCCCDU, 0x3F4DCDCEU, 0x3F4ECECFU, 0x3F4FCFD0U,
    0x3F50D0D1U, 0x3F51D1D2U, 0x3F52D2D3U, 0x3F53D3D4U, 0x3F54D4D5U, 0x3F55D5D6U, 0x3F56D6D7U, 0x3F57D7D8U,
    0x3F58D8D9U, 0x3F59D9DAU, 0x3F5ADADBU, 0x3F5BDBDCU, 0x3F5CDCDDU, 0x3F5DDDDEU, 0x3F5EDEDFU, 0x3F5FDFE0U,
    0x3F60E0E1U, 0x3F61E1E2U, 0x3F62E2E3U, 0x3F63E3E4U, 0x3F64E4E5U, 0x3F65E5E6U, 0x3F66E6E7U, 0x3F67E7E8U,
    0x3F68E8E9U, 0x3F69E9EAU, 0x3F6AEAEBU, 0x3F6BEBECU, 0x3F6CECEDU, 0x3F6DEDEEU, 0x3F6EEEEFU, 0x3F6FEFF0U,
    0x3F70F0F1U, 0x3F71F1F2U, 0x3F72F2F3U, 0x3F73F3F4U, 0x3F74F4F5U, 0x3F75F5F6U, 0x3F76F6F7U, 0x3F77F7F8U,
    0x3F78F8F9U, 0x3F79F9FAU, 0x3F7AFAFBU, 0x3F7BFBFCU, 0x3F7CFCFDU, 0x3F7DFDFEU, 0x3F7EFEFFU, 0x3F800000U
};

static uint32_t gpu_virgl_float_bits(uint8_t channel) {
    return gpu_virgl_unorm8_float_bits[channel];
}

static bool gpu_virgl_renderer_set_scanout(uint32_t resource_id) {
    if (!active || resource_id == 0U) return false;
    bool found = false;
    if (display_inventory.valid) {
        for (uint32_t i = 0U; i < display_inventory.scanout_count; ++i) {
            const struct nexus_virtio_gpu_scanout_info *scanout =
                &display_inventory.scanouts[i];
            if (!scanout->enabled || scanout->width == 0U ||
                scanout->height == 0U) continue;
            const uint32_t width = current_scanout_rect_width[i] != 0U
                ? current_scanout_rect_width[i] : scanout->width;
            const uint32_t height = current_scanout_rect_height[i] != 0U
                ? current_scanout_rect_height[i] : scanout->height;
            const struct virtio_gpu_set_scanout set = {
                .header = make_header(VIRTIO_GPU_CMD_SET_SCANOUT),
                .rectangle = {scanout->x, scanout->y, width, height},
                .scanout_id = i,
                .resource_id = resource_id
            };
            if (!submit_command(&set, sizeof(set))) return false;
            found = true;
        }
    }
    if (found) return true;
    const struct virtio_gpu_set_scanout set = {
        .header = make_header(VIRTIO_GPU_CMD_SET_SCANOUT),
        .rectangle = {0U, 0U, (uint32_t)width_pixels,
                      (uint32_t)height_pixels},
        .scanout_id = selected_scanout_id,
        .resource_id = resource_id
    };
    return submit_command(&set, sizeof(set));
}

static bool gpu_virgl_renderer_flush_batch_locked(void) {
    if (virgl_2d_batch_dwords == 0U) return true;
    if (virgl_2d_batch == NULL) return false;
    const bool submitted = virtio_gpu_3d_submit(
        virgl_2d_batch,
        virgl_2d_batch_dwords * sizeof(virgl_2d_batch[0]), NULL);
    if (!submitted) {
        virgl_2d_batch_dwords = 0U;
        virgl_2d_batch_blits = 0U;
        virgl_2d_renderer_active = false;
        return false;
    }
    if (UINT64_MAX - virgl_2d_completed_blits < virgl_2d_batch_blits)
        virgl_2d_completed_blits = UINT64_MAX;
    else
        virgl_2d_completed_blits += virgl_2d_batch_blits;
    virgl_2d_batch_dwords = 0U;
    virgl_2d_batch_blits = 0U;
    return true;
}

static bool gpu_virgl_renderer_get_swatch(
    uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha,
    uint32_t *resource_id) {
    if (resource_id == NULL) return false;
    const uint32_t rgba =
        ((uint32_t)red << 24) | ((uint32_t)green << 16) |
        ((uint32_t)blue << 8) | (uint32_t)alpha;

    for (uint32_t i = 0U; i < VIRTIO_GPU_RENDER_SWATCH_COUNT; ++i) {
        const struct virtio_gpu_render_swatch *swatch =
            &virgl_2d_swatches[i];
        if (swatch->valid && swatch->rgba == rgba) {
            *resource_id = swatch->resource_id;
            return true;
        }
    }

    const uint32_t slot =
        virgl_2d_next_swatch++ % VIRTIO_GPU_RENDER_SWATCH_COUNT;
    struct virtio_gpu_render_swatch *swatch = &virgl_2d_swatches[slot];
    /* A queued BLIT reads its source resource when the batch executes, not
     * when it is encoded. Never recolor a cache slot while older commands
     * still reference it: fence the current batch before mutating the swatch.
     */
    if (swatch->valid && swatch->rgba != rgba &&
        !gpu_virgl_renderer_flush_batch_locked())
        return false;
    if (swatch->resource_id == 0U) {
        const struct nexus_virtio_gpu_3d_resource_desc description = {
            .target = NEXUS_VIRGL_PIPE_TEXTURE_2D,
            .format = VIRTIO_GPU_VIRGL_FORMAT_BGRA8_UNORM,
            .bind = VIRTIO_GPU_VIRGL_BIND_RENDER_TARGET |
                    VIRTIO_GPU_VIRGL_BIND_SAMPLER_VIEW,
            .width = 1U,
            .height = 1U,
            .depth = 1U,
            .array_size = 1U,
            .last_level = 0U,
            .nr_samples = 0U,
            .flags = 0U
        };
        if (!virtio_gpu_3d_resource_create(
                &description, &swatch->resource_id)) return false;
    }

    const uint32_t color[4] = {
        gpu_virgl_float_bits(red),
        gpu_virgl_float_bits(green),
        gpu_virgl_float_bits(blue),
        gpu_virgl_float_bits(alpha)
    };
    if (!virtio_gpu_3d_clear_rgba32(swatch->resource_id, color, NULL))
        return false;
    swatch->rgba = rgba;
    swatch->valid = true;
    *resource_id = swatch->resource_id;
    return true;
}

bool virtio_gpu_3d_renderer_start(uint32_t width, uint32_t height) {
    if (!active || !virgl_context_created ||
        !virgl_command_submission_ready || width == 0U || height == 0U ||
        width > VIRTIO_GPU_MAX_3D_DIMENSION ||
        height > VIRTIO_GPU_MAX_3D_DIMENSION ||
        width > width_pixels || height > height_pixels ||
        virgl_2d_renderer_active) return false;

    if (virgl_2d_batch == NULL) {
        uint64_t physical = 0U;
        if (!memory_alloc_contiguous_pages(
                VIRTIO_GPU_RENDER_BATCH_PAGES, UINT64_MAX, &physical))
            return false;
        void *mapping = memory_phys_to_virt(physical);
        if (mapping == NULL) {
            (void)memory_free_contiguous_pages(
                physical, VIRTIO_GPU_RENDER_BATCH_PAGES);
            return false;
        }
        virgl_2d_batch = (uint32_t *)mapping;
        virgl_2d_batch_physical = physical;
        virgl_2d_batch_pages = VIRTIO_GPU_RENDER_BATCH_PAGES;
    }

    gpu_virgl_renderer_lock();
    virgl_2d_batch_dwords = 0U;
    virgl_2d_batch_blits = 0U;
    virgl_2d_damage = (struct nexus_graphics_damage){0};
    virgl_2d_damage_valid = false;
    virgl_2d_next_swatch = 0U;
    for (uint32_t i = 0U; i < VIRTIO_GPU_RENDER_SWATCH_COUNT; ++i)
        virgl_2d_swatches[i] = (struct virtio_gpu_render_swatch){0};

    const struct nexus_virtio_gpu_3d_resource_desc description = {
        .target = NEXUS_VIRGL_PIPE_TEXTURE_2D,
        .format = VIRTIO_GPU_VIRGL_FORMAT_BGRA8_UNORM,
        .bind = VIRTIO_GPU_VIRGL_BIND_RENDER_TARGET |
                VIRTIO_GPU_VIRGL_BIND_BLENDABLE |
                VIRTIO_GPU_VIRGL_BIND_DISPLAY_TARGET |
                VIRTIO_GPU_VIRGL_BIND_SCANOUT,
        .width = width,
        .height = height,
        .depth = 1U,
        .array_size = 1U,
        .last_level = 0U,
        .nr_samples = 0U,
        .flags = 0U
    };
    uint32_t target = 0U;
    if (!virtio_gpu_3d_resource_create(&description, &target)) {
        gpu_virgl_renderer_unlock();
        (void)memory_free_contiguous_pages(
            virgl_2d_batch_physical, virgl_2d_batch_pages);
        virgl_2d_batch = NULL;
        virgl_2d_batch_physical = 0U;
        virgl_2d_batch_pages = 0U;
        return false;
    }

    const uint32_t opaque_black[4] = {
        0U, 0U, 0U, 0x3F800000U
    };
    if (!virtio_gpu_3d_clear_rgba32(target, opaque_black, NULL) ||
        !gpu_virgl_renderer_set_scanout(target)) {
        (void)gpu_virgl_renderer_set_scanout(VIRTIO_GPU_RESOURCE_ID);
        (void)virtio_gpu_3d_resource_destroy(target);
        gpu_virgl_renderer_unlock();
        (void)memory_free_contiguous_pages(
            virgl_2d_batch_physical, virgl_2d_batch_pages);
        virgl_2d_batch = NULL;
        virgl_2d_batch_physical = 0U;
        virgl_2d_batch_pages = 0U;
        return false;
    }

    virgl_2d_render_resource = target;
    virgl_2d_render_width = width;
    virgl_2d_render_height = height;
    virgl_2d_renderer_active = true;
    gpu_virgl_renderer_unlock();
    serial_write("VIRTIO GPU: Virgl 3D render target is driving display scanout\r\n");
    return true;
}

bool virtio_gpu_3d_renderer_active(void) {
    return active && virgl_2d_renderer_active;
}

bool virtio_gpu_3d_renderer_fill_rect(uint32_t x, uint32_t y,
                                      uint32_t width, uint32_t height,
                                      uint8_t red, uint8_t green,
                                      uint8_t blue, uint8_t alpha) {
    if (!active || !virgl_2d_renderer_active || width == 0U ||
        height == 0U || x >= virgl_2d_render_width ||
        y >= virgl_2d_render_height) return false;

    if (width > virgl_2d_render_width - x)
        width = virgl_2d_render_width - x;
    if (height > virgl_2d_render_height - y)
        height = virgl_2d_render_height - y;
    if (width == 0U || height == 0U || alpha == 0U) return true;

    gpu_virgl_renderer_lock();
    if (!virgl_2d_renderer_active) {
        gpu_virgl_renderer_unlock();
        return false;
    }

    uint32_t swatch = 0U;
    if (!gpu_virgl_renderer_get_swatch(red, green, blue, alpha, &swatch)) {
        virgl_2d_renderer_active = false;
        gpu_virgl_renderer_unlock();
        return false;
    }

    if (virgl_2d_batch_dwords + NEXUS_VIRGL_BLIT_SEQUENCE_DWORDS >
        VIRTIO_GPU_RENDER_BATCH_DWORDS) {
        if (!gpu_virgl_renderer_flush_batch_locked()) {
            gpu_virgl_renderer_unlock();
            return false;
        }
    }

    size_t encoded_dwords = 0U;
    if (!nexus_virgl_encode_blit_swatch(
            &virgl_2d_batch[virgl_2d_batch_dwords],
            VIRTIO_GPU_RENDER_BATCH_DWORDS - virgl_2d_batch_dwords,
            virgl_2d_render_resource, swatch,
            VIRTIO_GPU_VIRGL_FORMAT_BGRA8_UNORM,
            x, y, width, height, alpha != 255U, &encoded_dwords) ||
        encoded_dwords != NEXUS_VIRGL_BLIT_SEQUENCE_DWORDS) {
        virgl_2d_renderer_active = false;
        gpu_virgl_renderer_unlock();
        return false;
    }
    virgl_2d_batch_dwords += encoded_dwords;
    if (virgl_2d_batch_blits != UINT32_MAX)
        ++virgl_2d_batch_blits;

    const struct nexus_graphics_damage rectangle = {
        x, y, width, height
    };
    if (!virgl_2d_damage_valid) {
        virgl_2d_damage = rectangle;
        virgl_2d_damage_valid = true;
    } else {
        const uint64_t left = virgl_2d_damage.x < x
            ? virgl_2d_damage.x : x;
        const uint64_t top = virgl_2d_damage.y < y
            ? virgl_2d_damage.y : y;
        const uint64_t old_right =
            virgl_2d_damage.x + virgl_2d_damage.width;
        const uint64_t old_bottom =
            virgl_2d_damage.y + virgl_2d_damage.height;
        const uint64_t right = old_right > (uint64_t)x + width
            ? old_right : (uint64_t)x + width;
        const uint64_t bottom = old_bottom > (uint64_t)y + height
            ? old_bottom : (uint64_t)y + height;
        virgl_2d_damage = (struct nexus_graphics_damage){
            left, top, right - left, bottom - top
        };
    }
    gpu_virgl_renderer_unlock();
    return true;
}

bool virtio_gpu_3d_renderer_present(void) {
    if (!active || !virgl_2d_renderer_active) return false;
    gpu_virgl_renderer_lock();
    if (!virgl_2d_renderer_active) {
        gpu_virgl_renderer_unlock();
        return false;
    }
    if (!virgl_2d_damage_valid) {
        gpu_virgl_renderer_unlock();
        return true;
    }
    if (!gpu_virgl_renderer_flush_batch_locked()) {
        gpu_virgl_renderer_unlock();
        return false;
    }
    const struct virtio_gpu_flush flush = {
        .header = make_header(VIRTIO_GPU_CMD_RESOURCE_FLUSH),
        .rectangle = {
            (uint32_t)virgl_2d_damage.x,
            (uint32_t)virgl_2d_damage.y,
            (uint32_t)virgl_2d_damage.width,
            (uint32_t)virgl_2d_damage.height
        },
        .resource_id = virgl_2d_render_resource,
        .padding = 0U
    };
    const bool presented = submit_command(&flush, sizeof(flush));
    if (presented) {
        if (virgl_2d_completed_frames != UINT64_MAX)
            ++virgl_2d_completed_frames;
        if (!virgl_2d_first_frame_logged) {
            serial_write("VIRTIO GPU: first Virgl desktop frame presented blits=");
            serial_write_hex(virgl_2d_completed_blits);
            serial_write(" fence=");
            serial_write_hex(virgl_last_completed_fence);
            serial_write("\r\n");
            virgl_2d_first_frame_logged = true;
        }
        virgl_2d_damage = (struct nexus_graphics_damage){0};
        virgl_2d_damage_valid = false;
    } else {
        virgl_2d_renderer_active = false;
    }
    gpu_virgl_renderer_unlock();
    return presented;
}

void virtio_gpu_3d_renderer_stop(void) {
    if (!active || virgl_2d_render_resource == 0U) return;
    gpu_virgl_renderer_lock();
    if (virgl_2d_renderer_active)
        (void)gpu_virgl_renderer_flush_batch_locked();
    (void)gpu_virgl_renderer_set_scanout(VIRTIO_GPU_RESOURCE_ID);
    virgl_2d_renderer_active = false;

    for (uint32_t i = 0U; i < VIRTIO_GPU_RENDER_SWATCH_COUNT; ++i) {
        if (virgl_2d_swatches[i].resource_id != 0U)
            (void)virtio_gpu_3d_resource_destroy(
                virgl_2d_swatches[i].resource_id);
        virgl_2d_swatches[i] = (struct virtio_gpu_render_swatch){0};
    }
    if (virgl_2d_render_resource != 0U)
        (void)virtio_gpu_3d_resource_destroy(virgl_2d_render_resource);
    virgl_2d_render_resource = 0U;
    virgl_2d_render_width = 0U;
    virgl_2d_render_height = 0U;
    virgl_2d_batch_dwords = 0U;
    virgl_2d_batch_blits = 0U;
    virgl_2d_damage = (struct nexus_graphics_damage){0};
    virgl_2d_damage_valid = false;
    gpu_virgl_renderer_unlock();

    if (virgl_2d_batch != NULL && virgl_2d_batch_pages != 0U) {
        (void)memory_free_contiguous_pages(
            virgl_2d_batch_physical, virgl_2d_batch_pages);
        virgl_2d_batch = NULL;
        virgl_2d_batch_physical = 0U;
        virgl_2d_batch_pages = 0U;
    }
}


bool virtio_gpu_3d_get_info(struct nexus_virtio_gpu_3d_info *info) {
    if (info == NULL) return false;
    *info = (struct nexus_virtio_gpu_3d_info){
        .virgl_feature_negotiated = virgl_feature_negotiated,
        .context_created = virgl_context_created,
        .command_submission_ready = virgl_command_submission_ready,
        .capset_id = virgl_capset_id,
        .capset_max_version = virgl_capset_max_version,
        .capset_max_size = virgl_capset_max_size,
        .gfxstream_capset_available = gfxstream_capset_available,
        .gfxstream_capset_max_version = gfxstream_capset_max_version,
        .gfxstream_capset_max_size = gfxstream_capset_max_size,
        .venus_capset_available = venus_capset_available,
        .venus_capset_max_version = venus_capset_max_version,
        .venus_capset_max_size = venus_capset_max_size,
        .last_submitted_fence = virgl_last_submitted_fence,
        .last_completed_fence = virgl_last_completed_fence,
        .failed_submissions = virgl_failed_submissions,
        .resources_allocated = tracked_resource_count,
        .resources_created_total = tracked_resource_total_created,
        .clear_commands_fenced = virgl_clear_commands_fenced,
        .last_clear_resource_id = virgl_last_clear_resource_id,
        .desktop_renderer_active = virgl_2d_renderer_active,
        .desktop_blits_completed = virgl_2d_completed_blits,
        .desktop_frames_presented = virgl_2d_completed_frames
    };
    return true;
}

bool virtio_gpu_active(void) {
    return active;
}

bool virtio_gpu_owns_pci_device(const struct nexus_pci_device *device) {
    return active && device != NULL && transport.pci == device;
}

void virtio_gpu_stop(void) {
    virtio_gpu_3d_renderer_stop();
    gpu_virgl_destroy_context();
    virgl_command_submission_ready = false;
    gpu_set_virtio_3d_submission_ready(false, 0U);
    active = false;
    if (transport.opened) virtio_pci_fail(&transport);
    serial_write("VIRTIO GPU: disabled; firmware framebuffer fallback selected\r\n");
}

