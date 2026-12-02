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
#define VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING 0x0107U
#define VIRTIO_GPU_CMD_GET_CAPSET_INFO 0x0108U
#define VIRTIO_GPU_CMD_GET_EDID 0x010AU
#define VIRTIO_GPU_CMD_CTX_CREATE 0x0200U
#define VIRTIO_GPU_CMD_CTX_DESTROY 0x0201U
#define VIRTIO_GPU_CMD_CTX_ATTACH_RESOURCE 0x0202U
#define VIRTIO_GPU_CMD_CTX_DETACH_RESOURCE 0x0203U
#define VIRTIO_GPU_CMD_RESOURCE_CREATE_3D 0x0204U
#define VIRTIO_GPU_CMD_TRANSFER_TO_HOST_3D 0x0205U
#define VIRTIO_GPU_CMD_TRANSFER_FROM_HOST_3D 0x0206U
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
#define VIRTIO_GPU_MAX_BUFFER_BYTES (4U * 1024U * 1024U)
#define VIRTIO_GPU_READBACK_MAX_BYTES (4U * 1024U * 1024U)
#define VIRTIO_GPU_VIRGL_FORMAT_B8G8R8A8_UNORM 1U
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

struct virtio_gpu_resource_detach_backing {
    struct virtio_gpu_header header;
    uint32_t resource_id;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_box {
    uint32_t x, y, z;
    uint32_t width, height, depth;
} __attribute__((packed));

struct virtio_gpu_transfer_host_3d {
    struct virtio_gpu_header header;
    struct virtio_gpu_box box;
    uint64_t offset;
    uint32_t resource_id;
    uint32_t level;
    uint32_t stride;
    uint32_t layer_stride;
} __attribute__((packed));

_Static_assert(sizeof(struct virtio_gpu_resource_detach_backing) == 32U,
               "VirtIO GPU RESOURCE_DETACH_BACKING command ABI");
_Static_assert(sizeof(struct virtio_gpu_box) == 24U,
               "VirtIO GPU 3D transfer box ABI");
_Static_assert(sizeof(struct virtio_gpu_transfer_host_3d) == 72U,
               "VirtIO GPU TRANSFER_FROM_HOST_3D command ABI");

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
    bool guest_backing_attached;
    bool index_data_valid;
    uint32_t resource_id;
    uint32_t index_count;
    uint32_t index_size;
    uint32_t maximum_index;
    uint64_t guest_backing_physical;
    uint64_t guest_backing_pages;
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
/* Shared command-stream scratch; serialized by resource_table_lock. */
static uint32_t virgl_draw_stream[VIRTIO_GPU_COMMAND_BYTES / sizeof(uint32_t)];

static uint32_t tracked_resource_count;
static uint32_t tracked_resource_total_created;
static uint32_t virgl_clear_commands_fenced;
static uint32_t virgl_last_clear_resource_id;
static bool virgl_render_readback_verified;
static size_t gpu_find_tracked_resource(uint32_t resource_id);
static bool gpu_resource_detach_guest_backing_locked(
    struct virtio_gpu_tracked_resource *resource);
static bool gpu_virgl_clear_readback_test(void);
static bool gpu_virgl_triangle_readback_test(void);
static bool gpu_resource_upload_triangle_vertices(uint32_t resource_id);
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

/*
 * Submit a control-queue operation whose host-side completion must be
 * explicitly fenced (not merely acknowledged as accepted). The queue lock
 * serializes fence IDs with SUBMIT_3D and other fenced transfers.
 */
static bool submit_command_fenced(const void *command,
                                  size_t command_length) {
    if (!active || command == NULL ||
        command_length < sizeof(struct virtio_gpu_header) ||
        command_length > VIRTIO_GPU_COMMAND_BYTES ||
        command_memory == NULL) return false;

    gpu_command_queue_lock();
    if (!active || virgl_next_fence == UINT64_MAX) {
        gpu_command_queue_unlock();
        return false;
    }

    const uint64_t fence = virgl_next_fence++;
    struct virtio_gpu_header request_header;
    const struct virtio_gpu_header *source_header =
        (const struct virtio_gpu_header *)command;
    request_header = *source_header;
    request_header.flags |= VIRTIO_GPU_FLAG_FENCE;
    request_header.fence_id = fence;

    zero_bytes(command_memory, command_length);
    copy_bytes(command_memory, (const uint8_t *)command, command_length);
    copy_bytes(command_memory, (const uint8_t *)&request_header,
               sizeof(request_header));
    zero_bytes(command_memory + VIRTIO_GPU_RESPONSE_OFFSET,
               VIRTIO_GPU_RESPONSE_CAPACITY);
    virgl_last_submitted_fence = fence;

    uint32_t response_length = 0U;
    if (!virtio_pci_queue_submit_pair(
            &control_queue, command_physical, (uint32_t)command_length,
            command_physical + VIRTIO_GPU_RESPONSE_OFFSET,
            VIRTIO_GPU_RESPONSE_CAPACITY, VIRTIO_GPU_COMMAND_TIMEOUT,
            &response_length) ||
        response_length < sizeof(struct virtio_gpu_header)) {
        if (virgl_failed_submissions != UINT32_MAX)
            ++virgl_failed_submissions;
        virgl_command_submission_ready = false;
        virgl_render_readback_verified = false;
        gpu_set_virtio_3d_submission_ready(false, 0U);
        gpu_set_virtio_3d_render_readback_verified(false);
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
        serial_write("VIRTIO GPU: fenced transfer response mismatch type/fence=");
        serial_write_hex(response_type);
        serial_write("/");
        serial_write_hex(response_fence);
        serial_write("\r\n");
        if (response_type == VIRTIO_GPU_RESP_OK_NODATA) {
            virgl_command_submission_ready = false;
            virgl_render_readback_verified = false;
            gpu_set_virtio_3d_submission_ready(false, 0U);
            gpu_set_virtio_3d_render_readback_verified(false);
        }
        gpu_command_queue_unlock();
        return false;
    }

    virgl_last_completed_fence = response_fence;
    gpu_command_queue_unlock();
    return true;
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
            (transport.features & VIRTIO_GPU_F_CONTEXT_INIT) != 0U;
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
            (transport.features & VIRTIO_GPU_F_CONTEXT_INIT) != 0U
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
            if (!gpu_resource_detach_guest_backing_locked(resource)) continue;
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
        (transport.features & VIRTIO_GPU_F_VIRGL) != 0U;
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
    virgl_last_clear_resource_id = 0U;
    virgl_render_readback_verified = false;
    gpu_set_virtio_3d_render_readback_verified(false);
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
    virgl_render_readback_verified =
        gpu_virgl_clear_readback_test() &&
        gpu_virgl_triangle_readback_test();
    gpu_set_virtio_3d_render_readback_verified(
        virgl_render_readback_verified);
    if (virgl_render_readback_verified) {
        serial_write("VIRTIO GPU: Virgl clear/triangle readback pixels verified; physical GPU execution is not established\r\n");
    } else {
        serial_write("VIRTIO GPU: Virgl queue ready, but clear/triangle render-target verification did not pass\r\n");
    }
    serial_write("VIRTIO GPU: desktop still uses CPU rasterization; general 3D acceleration is not enabled\r\n");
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
        VIRTIO_GPU_F_VIRGL | VIRTIO_GPU_F_EDID |
        VIRTIO_GPU_F_CONTEXT_INIT;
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

bool virtio_gpu_present_region(uint64_t x, uint64_t y,
                               uint64_t width, uint64_t height) {
    if (!active || width == 0U || height == 0U ||
        x >= width_pixels || y >= height_pixels) return false;
    if (width > width_pixels - x) width = width_pixels - x;
    if (height > height_pixels - y) height = height_pixels - y;
    if (width == 0U || height == 0U ||
        y > UINT64_MAX / pitch_bytes ||
        x > (UINT64_MAX - y * pitch_bytes) / 4U) return false;

    const uint64_t offset = y * pitch_bytes + x * 4U;
    const struct virtio_gpu_transfer transfer = {
        .header = make_header(VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D),
        .rectangle = {(uint32_t)x, (uint32_t)y,
                      (uint32_t)width, (uint32_t)height},
        .offset = offset,
        .resource_id = VIRTIO_GPU_RESOURCE_ID,
        .padding = 0U
    };
    if (!submit_command(&transfer, sizeof(transfer))) return false;

    const struct virtio_gpu_flush flush = {
        .header = make_header(VIRTIO_GPU_CMD_RESOURCE_FLUSH),
        .rectangle = {(uint32_t)x, (uint32_t)y,
                      (uint32_t)width, (uint32_t)height},
        .resource_id = VIRTIO_GPU_RESOURCE_ID,
        .padding = 0U
    };
    return submit_command(&flush, sizeof(flush));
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
        virgl_render_readback_verified = false;
        gpu_set_virtio_3d_submission_ready(false, 0U);
        gpu_set_virtio_3d_render_readback_verified(false);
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

/*
 * Release a temporary host-readback backing only after the device has
 * acknowledged RESOURCE_DETACH_BACKING. When a command times out, retain the
 * pages: the host may still own or be writing them, so freeing them would
 * create a DMA use-after-free.
 */
static bool gpu_resource_detach_guest_backing_locked(
    struct virtio_gpu_tracked_resource *resource) {
    if (resource == NULL) return false;
    if (resource->guest_backing_attached) {
        const struct virtio_gpu_resource_detach_backing detach = {
            .header = make_header(VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING),
            .resource_id = resource->resource_id,
            .padding = 0U
        };
        if (!submit_command(&detach, sizeof(detach))) return false;
        resource->guest_backing_attached = false;
    }
    if (resource->guest_backing_physical != 0U) {
        if (!memory_free_contiguous_pages(
                resource->guest_backing_physical,
                resource->guest_backing_pages)) return false;
        resource->guest_backing_physical = 0U;
        resource->guest_backing_pages = 0U;
    }
    return true;
}

bool virtio_gpu_3d_resource_create(
    const struct nexus_virtio_gpu_3d_resource_desc *description,
    uint32_t *resource_id) {
    if (description == NULL || resource_id == NULL ||
        !active || !virgl_context_created ||
        !virgl_command_submission_ready ||
        description->width == 0U || description->height == 0U ||
        description->depth == 0U || description->array_size == 0U ||
        description->array_size > VIRTIO_GPU_MAX_3D_DIMENSION ||
        description->last_level > 15U) return false;

    if (description->target == NEXUS_VIRGL_PIPE_BUFFER) {
        /* PIPE_BUFFER width is a byte count, not a texture dimension. */
        if (description->width > VIRTIO_GPU_MAX_BUFFER_BYTES ||
            description->height != 1U || description->depth != 1U ||
            description->array_size != 1U ||
            description->last_level != 0U ||
            description->nr_samples != 0U) return false;
    } else if (description->width > VIRTIO_GPU_MAX_3D_DIMENSION ||
               description->height > VIRTIO_GPU_MAX_3D_DIMENSION ||
               description->depth > VIRTIO_GPU_MAX_3D_DIMENSION) {
        return false;
    }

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
    if (!gpu_resource_detach_guest_backing_locked(resource)) return false;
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

/*
 * Upload a bounded buffer through guest DMA backing. The backing is released
 * only after TRANSFER_TO_HOST_3D has completed and RESOURCE_DETACH_BACKING is
 * acknowledged; ambiguous timeouts leave it registered to avoid DMA UAF.
 */
bool virtio_gpu_3d_resource_upload(uint32_t resource_id,
                                   const void *data, size_t data_length) {
    if (resource_id <= VIRTIO_GPU_RESOURCE_ID || data == NULL ||
        data_length == 0U || data_length > VIRTIO_GPU_READBACK_MAX_BYTES ||
        data_length > UINT32_MAX || !active || !virgl_context_created ||
        !virgl_command_submission_ready) return false;

    gpu_resource_table_lock();
    const size_t slot = gpu_find_tracked_resource(resource_id);
    if (slot == VIRTIO_GPU_MAX_3D_RESOURCES) {
        gpu_resource_table_unlock();
        return false;
    }

    struct virtio_gpu_tracked_resource *resource = &tracked_resources[slot];
    const struct nexus_virtio_gpu_3d_resource_desc *description =
        &resource->description;
    if (!resource->attached ||
        description->target != NEXUS_VIRGL_PIPE_BUFFER ||
        (description->bind &
         (NEXUS_VIRGL_PIPE_BIND_VERTEX_BUFFER |
          NEXUS_VIRGL_PIPE_BIND_INDEX_BUFFER)) == 0U ||
        description->width != data_length ||
        description->height != 1U || description->depth != 1U ||
        description->array_size != 1U || description->last_level != 0U ||
        description->nr_samples != 0U) {
        gpu_resource_table_unlock();
        return false;
    }

    /* A generic upload invalidates any previously checked index contents. */
    resource->index_data_valid = false;
    if (!gpu_resource_detach_guest_backing_locked(resource)) {
        gpu_resource_table_unlock();
        return false;
    }

    const uint64_t pages =
        ((uint64_t)data_length + NEXUS_PAGE_SIZE - 1U) / NEXUS_PAGE_SIZE;
    if (pages == 0U ||
        !memory_alloc_contiguous_pages(
            pages, 0x100000000ULL, &resource->guest_backing_physical)) {
        gpu_resource_table_unlock();
        return false;
    }
    resource->guest_backing_pages = pages;
    volatile uint8_t *backing = (volatile uint8_t *)memory_phys_to_virt(
        resource->guest_backing_physical);
    if (backing == NULL) {
        (void)gpu_resource_detach_guest_backing_locked(resource);
        gpu_resource_table_unlock();
        return false;
    }

    const uint32_t allocation_bytes =
        (uint32_t)(pages * NEXUS_PAGE_SIZE);
    zero_bytes(backing, allocation_bytes);
    copy_bytes(backing, (const uint8_t *)data, data_length);
    __atomic_thread_fence(__ATOMIC_RELEASE);

    const struct virtio_gpu_attach_backing attach = {
        .header = make_header(VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING),
        .resource_id = resource_id,
        .entry_count = 1U,
        .entry = {
            .address = resource->guest_backing_physical,
            .length = (uint32_t)data_length,
            .padding = 0U
        }
    };
    /* Set before submission so a timeout never frees possibly attached DMA. */
    resource->guest_backing_attached = true;
    if (!submit_command(&attach, sizeof(attach))) {
        (void)gpu_resource_detach_guest_backing_locked(resource);
        gpu_resource_table_unlock();
        return false;
    }

    const struct virtio_gpu_transfer_host_3d transfer = {
        .header = {
            .type = VIRTIO_GPU_CMD_TRANSFER_TO_HOST_3D,
            .flags = 0U,
            .fence_id = 0U,
            .context_id = VIRTIO_GPU_CONTEXT_ID,
            .padding = 0U
        },
        .box = {
            .x = 0U, .y = 0U, .z = 0U,
            .width = (uint32_t)data_length,
            .height = 1U,
            .depth = 1U
        },
        .offset = 0U,
        .resource_id = resource_id,
        .level = 0U,
        .stride = 0U,
        .layer_stride = 0U
    };
    if (!submit_command_fenced(&transfer, sizeof(transfer))) {
        /* A timed-out transfer may still read from the attached guest pages. */
        gpu_resource_table_unlock();
        return false;
    }

    /*
     * Upload is complete even if detachment fails. In that case the pages
     * remain associated with the resource and destruction retries the detach.
     */
    (void)gpu_resource_detach_guest_backing_locked(resource);
    gpu_resource_table_unlock();
    return true;
}

bool virtio_gpu_3d_resource_upload_indices(
    uint32_t resource_id, const void *indices,
    uint32_t index_count, uint32_t index_size) {
    if (resource_id <= VIRTIO_GPU_RESOURCE_ID || indices == NULL ||
        index_count < 3U || (index_count % 3U) != 0U ||
        (index_size != 2U && index_size != 4U) ||
        index_count > VIRTIO_GPU_MAX_BUFFER_BYTES / index_size)
        return false;

    const size_t data_length = (size_t)index_count * index_size;
    const uint8_t *bytes = (const uint8_t *)indices;
    uint32_t maximum_index = 0U;
    for (uint32_t i = 0U; i < index_count; ++i) {
        const size_t offset = (size_t)i * index_size;
        uint32_t value = (uint32_t)bytes[offset] |
                         ((uint32_t)bytes[offset + 1U] << 8U);
        if (index_size == 4U) {
            value |= ((uint32_t)bytes[offset + 2U] << 16U) |
                     ((uint32_t)bytes[offset + 3U] << 24U);
        }
        if (value > maximum_index) maximum_index = value;
    }

    /* Check the intended resource role and invalidate stale index metadata. */
    gpu_resource_table_lock();
    const size_t initial_slot = gpu_find_tracked_resource(resource_id);
    if (initial_slot == VIRTIO_GPU_MAX_3D_RESOURCES) {
        gpu_resource_table_unlock();
        return false;
    }
    struct virtio_gpu_tracked_resource *resource =
        &tracked_resources[initial_slot];
    const struct nexus_virtio_gpu_3d_resource_desc *description =
        &resource->description;
    const bool valid_resource =
        resource->attached &&
        description->target == NEXUS_VIRGL_PIPE_BUFFER &&
        (description->bind & NEXUS_VIRGL_PIPE_BIND_INDEX_BUFFER) != 0U &&
        description->width == data_length &&
        description->height == 1U && description->depth == 1U &&
        description->array_size == 1U &&
        description->last_level == 0U && description->nr_samples == 0U;
    resource->index_data_valid = false;
    gpu_resource_table_unlock();
    if (!valid_resource) return false;

    if (!virtio_gpu_3d_resource_upload(resource_id, indices, data_length))
        return false;

    /*
     * Publish the validated maximum only after the fenced upload succeeded.
     * A concurrent destroy/reset makes the second lookup fail closed.
     */
    gpu_resource_table_lock();
    const size_t final_slot = gpu_find_tracked_resource(resource_id);
    if (final_slot == VIRTIO_GPU_MAX_3D_RESOURCES) {
        gpu_resource_table_unlock();
        return false;
    }
    resource = &tracked_resources[final_slot];
    if (!resource->attached ||
        resource->description.target != NEXUS_VIRGL_PIPE_BUFFER ||
        (resource->description.bind & NEXUS_VIRGL_PIPE_BIND_INDEX_BUFFER) == 0U ||
        resource->description.width != data_length) {
        gpu_resource_table_unlock();
        return false;
    }
    resource->index_count = index_count;
    resource->index_size = index_size;
    resource->maximum_index = maximum_index;
    resource->index_data_valid = true;
    gpu_resource_table_unlock();
    return true;
}

bool virtio_gpu_3d_draw_triangles_rgba32(
    uint32_t render_target_resource_id, uint32_t vertex_resource_id,
    uint32_t vertex_count, const uint32_t rgba[4],
    uint64_t *completed_fence) {
    if (render_target_resource_id <= VIRTIO_GPU_RESOURCE_ID ||
        vertex_resource_id <= VIRTIO_GPU_RESOURCE_ID ||
        render_target_resource_id == vertex_resource_id || rgba == NULL ||
        vertex_count < 3U || (vertex_count % 3U) != 0U ||
        vertex_count > VIRTIO_GPU_READBACK_MAX_BYTES / 12U ||
        !active || !virgl_context_created ||
        !virgl_command_submission_ready) return false;

    gpu_resource_table_lock();
    const size_t target_slot =
        gpu_find_tracked_resource(render_target_resource_id);
    const size_t vertex_slot =
        gpu_find_tracked_resource(vertex_resource_id);
    if (target_slot == VIRTIO_GPU_MAX_3D_RESOURCES ||
        vertex_slot == VIRTIO_GPU_MAX_3D_RESOURCES) {
        gpu_resource_table_unlock();
        return false;
    }

    const struct nexus_virtio_gpu_3d_resource_desc *target =
        &tracked_resources[target_slot].description;
    const struct nexus_virtio_gpu_3d_resource_desc *vertices =
        &tracked_resources[vertex_slot].description;
    const uint32_t required_vertex_bytes = vertex_count * 12U;
    if (!tracked_resources[target_slot].attached ||
        !tracked_resources[vertex_slot].attached ||
        target->target != NEXUS_VIRGL_PIPE_TEXTURE_2D ||
        target->format != VIRTIO_GPU_VIRGL_FORMAT_B8G8R8A8_UNORM ||
        (target->bind & NEXUS_VIRGL_PIPE_BIND_RENDER_TARGET) == 0U ||
        target->width == 0U || target->height == 0U ||
        target->depth != 1U || target->array_size != 1U ||
        target->last_level != 0U || target->nr_samples != 0U ||
        vertices->target != NEXUS_VIRGL_PIPE_BUFFER ||
        (vertices->bind & NEXUS_VIRGL_PIPE_BIND_VERTEX_BUFFER) == 0U ||
        vertices->width != required_vertex_bytes ||
        vertices->height != 1U || vertices->depth != 1U ||
        vertices->array_size != 1U || vertices->last_level != 0U ||
        vertices->nr_samples != 0U) {
        gpu_resource_table_unlock();
        return false;
    }

    uint32_t stream[512U];
    size_t stream_dwords = 0U;
    const bool encoded = nexus_virgl_encode_triangles_rgba32(
        stream, sizeof(stream) / sizeof(stream[0]),
        render_target_resource_id, vertex_resource_id, vertex_count,
        target->width, target->height, rgba, &stream_dwords);
    if (!encoded) {
        gpu_resource_table_unlock();
        return false;
    }

    const bool drawn = virtio_gpu_3d_submit(
        stream, stream_dwords * sizeof(stream[0]), completed_fence);
    gpu_resource_table_unlock();
    return drawn;
}

bool virtio_gpu_3d_draw_indexed_triangles_rgba32(
    uint32_t render_target_resource_id, uint32_t vertex_resource_id,
    uint32_t index_resource_id, const uint32_t rgba[4],
    uint64_t *completed_fence) {
    if (render_target_resource_id <= VIRTIO_GPU_RESOURCE_ID ||
        vertex_resource_id <= VIRTIO_GPU_RESOURCE_ID ||
        index_resource_id <= VIRTIO_GPU_RESOURCE_ID || rgba == NULL ||
        render_target_resource_id == vertex_resource_id ||
        render_target_resource_id == index_resource_id ||
        vertex_resource_id == index_resource_id ||
        !active || !virgl_context_created ||
        !virgl_command_submission_ready) return false;

    gpu_resource_table_lock();
    const size_t target_slot =
        gpu_find_tracked_resource(render_target_resource_id);
    const size_t vertex_slot =
        gpu_find_tracked_resource(vertex_resource_id);
    const size_t index_slot =
        gpu_find_tracked_resource(index_resource_id);
    if (target_slot == VIRTIO_GPU_MAX_3D_RESOURCES ||
        vertex_slot == VIRTIO_GPU_MAX_3D_RESOURCES ||
        index_slot == VIRTIO_GPU_MAX_3D_RESOURCES) {
        gpu_resource_table_unlock();
        return false;
    }

    const struct virtio_gpu_tracked_resource *target_resource =
        &tracked_resources[target_slot];
    const struct virtio_gpu_tracked_resource *vertex_resource =
        &tracked_resources[vertex_slot];
    const struct virtio_gpu_tracked_resource *index_resource =
        &tracked_resources[index_slot];
    const struct nexus_virtio_gpu_3d_resource_desc *target =
        &target_resource->description;
    const struct nexus_virtio_gpu_3d_resource_desc *vertices =
        &vertex_resource->description;
    const struct nexus_virtio_gpu_3d_resource_desc *indices =
        &index_resource->description;

    const uint64_t required_index_bytes =
        (uint64_t)index_resource->index_count * index_resource->index_size;
    const bool valid =
        target_resource->attached && vertex_resource->attached &&
        index_resource->attached && index_resource->index_data_valid &&
        target->target == NEXUS_VIRGL_PIPE_TEXTURE_2D &&
        target->format == VIRTIO_GPU_VIRGL_FORMAT_B8G8R8A8_UNORM &&
        (target->bind & NEXUS_VIRGL_PIPE_BIND_RENDER_TARGET) != 0U &&
        target->width != 0U && target->height != 0U &&
        target->depth == 1U && target->array_size == 1U &&
        target->last_level == 0U && target->nr_samples == 0U &&
        vertices->target == NEXUS_VIRGL_PIPE_BUFFER &&
        (vertices->bind & NEXUS_VIRGL_PIPE_BIND_VERTEX_BUFFER) != 0U &&
        vertices->width >= NEXUS_VIRGL_TRIANGLE_VERTEX_BYTES &&
        (vertices->width % 12U) == 0U &&
        vertices->height == 1U && vertices->depth == 1U &&
        vertices->array_size == 1U && vertices->last_level == 0U &&
        vertices->nr_samples == 0U &&
        indices->target == NEXUS_VIRGL_PIPE_BUFFER &&
        (indices->bind & NEXUS_VIRGL_PIPE_BIND_INDEX_BUFFER) != 0U &&
        (index_resource->index_size == 2U ||
         index_resource->index_size == 4U) &&
        index_resource->index_count >= 3U &&
        (index_resource->index_count % 3U) == 0U &&
        indices->width == required_index_bytes &&
        indices->height == 1U && indices->depth == 1U &&
        indices->array_size == 1U && indices->last_level == 0U &&
        indices->nr_samples == 0U &&
        index_resource->maximum_index < vertices->width / 12U;
    if (!valid) {
        gpu_resource_table_unlock();
        return false;
    }

    uint32_t stream[512U];
    size_t stream_dwords = 0U;
    const bool encoded = nexus_virgl_encode_indexed_triangles_rgba32(
        stream, sizeof(stream) / sizeof(stream[0]),
        render_target_resource_id, vertex_resource_id, index_resource_id,
        index_resource->index_count, index_resource->index_size, 0U,
        index_resource->maximum_index, target->width, target->height,
        rgba, &stream_dwords);
    if (!encoded) {
        gpu_resource_table_unlock();
        return false;
    }

    const bool drawn = virtio_gpu_3d_submit(
        stream, stream_dwords * sizeof(stream[0]), completed_fence);
    gpu_resource_table_unlock();
    return drawn;
}

bool virtio_gpu_3d_draw_indexed_mesh_tgsi_rgba32(
    uint32_t render_target_resource_id, uint32_t vertex_resource_id,
    uint32_t index_resource_id, uint32_t vertex_count,
    uint32_t vertex_stride,
    const struct nexus_virgl_vertex_element *elements,
    uint32_t element_count, const char *vertex_shader_tgsi,
    const char *fragment_shader_tgsi, const uint32_t fragment_rgba[4],
    uint64_t *completed_fence) {
    if (render_target_resource_id <= VIRTIO_GPU_RESOURCE_ID ||
        vertex_resource_id <= VIRTIO_GPU_RESOURCE_ID ||
        index_resource_id <= VIRTIO_GPU_RESOURCE_ID ||
        render_target_resource_id == vertex_resource_id ||
        render_target_resource_id == index_resource_id ||
        vertex_resource_id == index_resource_id ||
        vertex_count < 3U || (vertex_count % 3U) != 0U ||
        vertex_stride == 0U || elements == NULL ||
        element_count == 0U ||
        element_count > NEXUS_VIRGL_MAX_VERTEX_ELEMENTS ||
        vertex_shader_tgsi == NULL || fragment_shader_tgsi == NULL ||
        fragment_rgba == NULL || !active ||
        !virgl_context_created || !virgl_command_submission_ready)
        return false;

    gpu_resource_table_lock();
    const size_t target_slot =
        gpu_find_tracked_resource(render_target_resource_id);
    const size_t vertex_slot =
        gpu_find_tracked_resource(vertex_resource_id);
    const size_t index_slot =
        gpu_find_tracked_resource(index_resource_id);
    if (target_slot == VIRTIO_GPU_MAX_3D_RESOURCES ||
        vertex_slot == VIRTIO_GPU_MAX_3D_RESOURCES ||
        index_slot == VIRTIO_GPU_MAX_3D_RESOURCES) {
        gpu_resource_table_unlock();
        return false;
    }

    const struct virtio_gpu_tracked_resource *target_resource =
        &tracked_resources[target_slot];
    const struct virtio_gpu_tracked_resource *vertex_resource =
        &tracked_resources[vertex_slot];
    const struct virtio_gpu_tracked_resource *index_resource =
        &tracked_resources[index_slot];
    const struct nexus_virtio_gpu_3d_resource_desc *target =
        &target_resource->description;
    const struct nexus_virtio_gpu_3d_resource_desc *vertices =
        &vertex_resource->description;
    const struct nexus_virtio_gpu_3d_resource_desc *indices =
        &index_resource->description;
    const uint64_t required_vertex_bytes =
        (uint64_t)vertex_count * vertex_stride;
    const uint64_t required_index_bytes =
        (uint64_t)index_resource->index_count * index_resource->index_size;
    const bool valid =
        target_resource->attached && vertex_resource->attached &&
        index_resource->attached && index_resource->index_data_valid &&
        target->target == NEXUS_VIRGL_PIPE_TEXTURE_2D &&
        target->format == VIRTIO_GPU_VIRGL_FORMAT_B8G8R8A8_UNORM &&
        (target->bind & NEXUS_VIRGL_PIPE_BIND_RENDER_TARGET) != 0U &&
        target->width != 0U && target->height != 0U &&
        target->depth == 1U && target->array_size == 1U &&
        target->last_level == 0U && target->nr_samples == 0U &&
        vertices->target == NEXUS_VIRGL_PIPE_BUFFER &&
        (vertices->bind & NEXUS_VIRGL_PIPE_BIND_VERTEX_BUFFER) != 0U &&
        vertices->width <= VIRTIO_GPU_MAX_BUFFER_BYTES &&
        vertices->width >= required_vertex_bytes &&
        vertices->height == 1U && vertices->depth == 1U &&
        vertices->array_size == 1U && vertices->last_level == 0U &&
        vertices->nr_samples == 0U &&
        indices->target == NEXUS_VIRGL_PIPE_BUFFER &&
        (indices->bind & NEXUS_VIRGL_PIPE_BIND_INDEX_BUFFER) != 0U &&
        (index_resource->index_size == 2U ||
         index_resource->index_size == 4U) &&
        index_resource->index_count >= 3U &&
        (index_resource->index_count % 3U) == 0U &&
        indices->width == required_index_bytes &&
        indices->height == 1U && indices->depth == 1U &&
        indices->array_size == 1U && indices->last_level == 0U &&
        indices->nr_samples == 0U &&
        index_resource->maximum_index < vertex_count;
    if (!valid) {
        gpu_resource_table_unlock();
        return false;
    }

    size_t stream_dwords = 0U;
    const bool encoded =
        nexus_virgl_encode_indexed_triangles_tgsi_layout_rgba32(
            virgl_draw_stream,
            sizeof(virgl_draw_stream) / sizeof(virgl_draw_stream[0]),
            render_target_resource_id, vertex_resource_id,
            index_resource_id, index_resource->index_count,
            index_resource->index_size, 0U, index_resource->maximum_index,
            vertex_stride, elements, element_count,
            target->width, target->height,
            vertex_shader_tgsi, fragment_shader_tgsi,
            fragment_rgba, &stream_dwords);
    if (!encoded) {
        gpu_resource_table_unlock();
        return false;
    }

    const bool drawn = virtio_gpu_3d_submit(
        virgl_draw_stream, stream_dwords * sizeof(virgl_draw_stream[0]),
        completed_fence);
    gpu_resource_table_unlock();
    return drawn;
}

bool virtio_gpu_3d_draw_mesh_tgsi_rgba32(
    uint32_t render_target_resource_id, uint32_t vertex_resource_id,
    uint32_t vertex_count, uint32_t vertex_stride,
    const struct nexus_virgl_vertex_element *elements,
    uint32_t element_count, const char *vertex_shader_tgsi,
    const char *fragment_shader_tgsi, const uint32_t fragment_rgba[4],
    uint64_t *completed_fence) {
    if (render_target_resource_id <= VIRTIO_GPU_RESOURCE_ID ||
        vertex_resource_id <= VIRTIO_GPU_RESOURCE_ID ||
        render_target_resource_id == vertex_resource_id ||
        vertex_count < 3U || (vertex_count % 3U) != 0U ||
        vertex_stride == 0U || elements == NULL ||
        element_count == 0U ||
        element_count > NEXUS_VIRGL_MAX_VERTEX_ELEMENTS ||
        vertex_shader_tgsi == NULL || fragment_shader_tgsi == NULL ||
        fragment_rgba == NULL || !active ||
        !virgl_context_created || !virgl_command_submission_ready)
        return false;

    gpu_resource_table_lock();
    const size_t target_slot =
        gpu_find_tracked_resource(render_target_resource_id);
    const size_t vertex_slot =
        gpu_find_tracked_resource(vertex_resource_id);
    if (target_slot == VIRTIO_GPU_MAX_3D_RESOURCES ||
        vertex_slot == VIRTIO_GPU_MAX_3D_RESOURCES) {
        gpu_resource_table_unlock();
        return false;
    }

    const struct virtio_gpu_tracked_resource *target_resource =
        &tracked_resources[target_slot];
    const struct virtio_gpu_tracked_resource *vertex_resource =
        &tracked_resources[vertex_slot];
    const struct nexus_virtio_gpu_3d_resource_desc *target =
        &target_resource->description;
    const struct nexus_virtio_gpu_3d_resource_desc *vertices =
        &vertex_resource->description;
    const uint64_t required_vertex_bytes =
        (uint64_t)vertex_count * vertex_stride;
    const bool valid =
        target_resource->attached && vertex_resource->attached &&
        target->target == NEXUS_VIRGL_PIPE_TEXTURE_2D &&
        target->format == VIRTIO_GPU_VIRGL_FORMAT_B8G8R8A8_UNORM &&
        (target->bind & NEXUS_VIRGL_PIPE_BIND_RENDER_TARGET) != 0U &&
        target->width != 0U && target->height != 0U &&
        target->depth == 1U && target->array_size == 1U &&
        target->last_level == 0U && target->nr_samples == 0U &&
        vertices->target == NEXUS_VIRGL_PIPE_BUFFER &&
        (vertices->bind & NEXUS_VIRGL_PIPE_BIND_VERTEX_BUFFER) != 0U &&
        vertices->width <= VIRTIO_GPU_MAX_BUFFER_BYTES &&
        vertices->width >= required_vertex_bytes &&
        vertices->height == 1U && vertices->depth == 1U &&
        vertices->array_size == 1U && vertices->last_level == 0U &&
        vertices->nr_samples == 0U;
    if (!valid) {
        gpu_resource_table_unlock();
        return false;
    }

    size_t stream_dwords = 0U;
    const bool encoded = nexus_virgl_encode_triangles_tgsi_layout_rgba32(
        virgl_draw_stream,
        sizeof(virgl_draw_stream) / sizeof(virgl_draw_stream[0]),
        render_target_resource_id, vertex_resource_id,
        vertex_count, vertex_stride, elements, element_count,
        target->width, target->height, vertex_shader_tgsi,
        fragment_shader_tgsi, fragment_rgba, &stream_dwords);
    if (!encoded) {
        gpu_resource_table_unlock();
        return false;
    }

    const bool drawn = virtio_gpu_3d_submit(
        virgl_draw_stream, stream_dwords * sizeof(virgl_draw_stream[0]),
        completed_fence);
    gpu_resource_table_unlock();
    return drawn;
}

bool virtio_gpu_3d_draw_triangle_rgba32(
    uint32_t render_target_resource_id, uint32_t vertex_resource_id,
    const uint32_t rgba[4], uint64_t *completed_fence) {
    return virtio_gpu_3d_draw_triangles_rgba32(
        render_target_resource_id, vertex_resource_id, 3U,
        rgba, completed_fence);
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
        (transport.features & VIRTIO_GPU_F_EDID) == 0U ||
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

/*
 * Upload a tightly-packed float3 VBO through guest DMA backing. The backing
 * remains owned by the tracked resource until RESOURCE_DETACH_BACKING has
 * been acknowledged. TRANSFER_TO_HOST_3D is fenced before the draw consumes it.
 */
static bool gpu_resource_upload_triangle_vertices(uint32_t resource_id) {
    static const uint32_t vertex_words[9] = {
        0x00000000U, 0x3F400000U, 0x00000000U,
        0xBF400000U, 0xBF400000U, 0x00000000U,
        0x3F400000U, 0xBF400000U, 0x00000000U
    };
    return virtio_gpu_3d_resource_upload(
        resource_id, vertex_words, sizeof(vertex_words));
}

bool virtio_gpu_3d_readback_rgba8(
    uint32_t resource_id, uint8_t *rgba_pixels, size_t pixel_capacity,
    struct nexus_virtio_gpu_3d_readback_result *result) {
    if (result != NULL)
        *result = (struct nexus_virtio_gpu_3d_readback_result){0};
    if (resource_id <= VIRTIO_GPU_RESOURCE_ID || rgba_pixels == NULL ||
        result == NULL || !active || !virgl_context_created ||
        !virgl_command_submission_ready) return false;

    gpu_resource_table_lock();
    const size_t slot = gpu_find_tracked_resource(resource_id);
    if (slot == VIRTIO_GPU_MAX_3D_RESOURCES) {
        gpu_resource_table_unlock();
        return false;
    }

    struct virtio_gpu_tracked_resource *resource = &tracked_resources[slot];
    const struct nexus_virtio_gpu_3d_resource_desc *description =
        &resource->description;
    if (!resource->attached ||
        description->target != NEXUS_VIRGL_PIPE_TEXTURE_2D ||
        description->format != VIRTIO_GPU_VIRGL_FORMAT_B8G8R8A8_UNORM ||
        (description->bind & NEXUS_VIRGL_PIPE_BIND_RENDER_TARGET) == 0U ||
        description->width == 0U || description->height == 0U ||
        description->depth != 1U || description->array_size != 1U ||
        description->last_level != 0U || description->nr_samples > 1U) {
        gpu_resource_table_unlock();
        return false;
    }

    const uint64_t row_bytes = (uint64_t)description->width * 4U;
    if (row_bytes > UINT32_MAX ||
        description->height > UINT64_MAX / row_bytes) {
        gpu_resource_table_unlock();
        return false;
    }
    const uint64_t total_bytes = row_bytes * description->height;
    if (total_bytes == 0U ||
        total_bytes > VIRTIO_GPU_READBACK_MAX_BYTES ||
        total_bytes > UINT32_MAX || total_bytes > pixel_capacity) {
        gpu_resource_table_unlock();
        return false;
    }

    /* Reclaim any retained backing from an earlier ambiguous timeout. */
    if (!gpu_resource_detach_guest_backing_locked(resource)) {
        gpu_resource_table_unlock();
        return false;
    }

    const uint64_t pages =
        (total_bytes + NEXUS_PAGE_SIZE - 1U) / NEXUS_PAGE_SIZE;
    if (pages == 0U ||
        pages > UINT32_MAX / NEXUS_PAGE_SIZE ||
        !memory_alloc_contiguous_pages(
            pages, 0x100000000ULL,
            &resource->guest_backing_physical)) {
        gpu_resource_table_unlock();
        return false;
    }
    resource->guest_backing_pages = pages;
    volatile uint8_t *backing = (volatile uint8_t *)memory_phys_to_virt(
        resource->guest_backing_physical);
    if (backing == NULL) {
        (void)gpu_resource_detach_guest_backing_locked(resource);
        gpu_resource_table_unlock();
        return false;
    }

    const uint32_t allocation_bytes =
        (uint32_t)(pages * NEXUS_PAGE_SIZE);
    for (uint32_t i = 0U; i < allocation_bytes; ++i)
        backing[i] = 0xA5U;

    const struct virtio_gpu_attach_backing attach = {
        .header = make_header(VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING),
        .resource_id = resource_id,
        .entry_count = 1U,
        .entry = {
            .address = resource->guest_backing_physical,
            .length = allocation_bytes,
            .padding = 0U
        }
    };
    /*
     * Treat attach as potentially live before issuing it. If the response
     * times out, cleanup must not release pages unless DETACH is acknowledged.
     */
    resource->guest_backing_attached = true;
    if (!submit_command(&attach, sizeof(attach))) {
        (void)gpu_resource_detach_guest_backing_locked(resource);
        gpu_resource_table_unlock();
        return false;
    }

    const struct virtio_gpu_transfer_host_3d transfer = {
        .header = {
            .type = VIRTIO_GPU_CMD_TRANSFER_FROM_HOST_3D,
            .flags = 0U,
            .fence_id = 0U,
            .context_id = VIRTIO_GPU_CONTEXT_ID,
            .padding = 0U
        },
        .box = {
            .x = 0U, .y = 0U, .z = 0U,
            .width = description->width,
            .height = description->height,
            .depth = 1U
        },
        .offset = 0U,
        .resource_id = resource_id,
        .level = 0U,
        .stride = (uint32_t)row_bytes,
        .layer_stride = (uint32_t)total_bytes
    };
    if (!submit_command_fenced(&transfer, sizeof(transfer))) {
        /*
         * Keep the DMA backing attached: on a timeout or fence mismatch the
         * host may still be writing it, so neither read nor free it yet.
         */
        gpu_resource_table_unlock();
        return false;
    }

    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (!nexus_virgl_convert_bgra8_to_rgba8(
            backing, (size_t)row_bytes, description->width,
            description->height, rgba_pixels, pixel_capacity)) {
        (void)gpu_resource_detach_guest_backing_locked(resource);
        gpu_resource_table_unlock();
        return false;
    }

    result->width = description->width;
    result->height = description->height;
    result->row_stride_bytes = (uint32_t)row_bytes;
    result->pixels_read = description->width * description->height;

    /*
     * A failed detach is not a failed readback: the caller already owns a
     * verified copy. Retain the backing pages in the resource record so that
     * resource destruction retries detachment before freeing them.
     */
    (void)gpu_resource_detach_guest_backing_locked(resource);
    gpu_resource_table_unlock();
    return true;
}

static bool gpu_virgl_clear_readback_test(void) {
    const struct nexus_virtio_gpu_3d_resource_desc description = {
        .target = NEXUS_VIRGL_PIPE_TEXTURE_2D,
        .format = VIRTIO_GPU_VIRGL_FORMAT_B8G8R8A8_UNORM,
        .bind = NEXUS_VIRGL_PIPE_BIND_RENDER_TARGET,
        .width = 16U,
        .height = 16U,
        .depth = 1U,
        .array_size = 1U,
        .last_level = 0U,
        .nr_samples = 0U,
        .flags = 0U
    };
    const uint32_t opaque_red[4] = {
        0x3F800000U, 0x00000000U, 0x00000000U, 0x3F800000U
    };
    uint32_t resource_id = 0U;
    if (!virtio_gpu_3d_resource_create(&description, &resource_id))
        return false;

    uint8_t pixels[16U * 16U * 4U];
    struct nexus_virtio_gpu_3d_readback_result result = {0};
    const bool cleared =
        virtio_gpu_3d_clear_rgba32(resource_id, opaque_red, NULL);
    const bool read_back = cleared &&
        virtio_gpu_3d_readback_rgba8(
            resource_id, pixels, sizeof(pixels), &result);
    bool pixels_match = read_back &&
        result.width == 16U && result.height == 16U &&
        result.pixels_read == 256U &&
        result.row_stride_bytes == 16U * 4U;
    if (pixels_match) {
        for (size_t i = 0U; i < sizeof(pixels); i += 4U) {
            if (pixels[i + 0U] != 255U ||
                pixels[i + 1U] != 0U ||
                pixels[i + 2U] != 0U ||
                pixels[i + 3U] != 255U) {
                pixels_match = false;
                break;
            }
        }
    }
    const bool destroyed =
        virtio_gpu_3d_resource_destroy(resource_id);
    return pixels_match && destroyed;
}

/*
 * Draw a red triangle over a green clear and verify an interior pixel plus an
 * exterior pixel after fenced host-to-guest readback. This exercises a small
 * Gallium/Virgl pipeline, not a general OpenGL/Vulkan driver or physical-GPU
 * certification.
 */
static bool gpu_virgl_triangle_readback_test(void) {
    const struct nexus_virtio_gpu_3d_resource_desc target_description = {
        .target = NEXUS_VIRGL_PIPE_TEXTURE_2D,
        .format = NEXUS_VIRGL_FORMAT_B8G8R8A8_UNORM,
        .bind = NEXUS_VIRGL_PIPE_BIND_RENDER_TARGET,
        .width = 16U, .height = 16U,
        .depth = 1U, .array_size = 1U, .last_level = 0U,
        .nr_samples = 0U, .flags = 0U
    };
    const struct nexus_virtio_gpu_3d_resource_desc vertex_description = {
        .target = NEXUS_VIRGL_PIPE_BUFFER,
        .format = 0U,
        .bind = NEXUS_VIRGL_PIPE_BIND_VERTEX_BUFFER,
        .width = NEXUS_VIRGL_TRIANGLE_VERTEX_BYTES,
        .height = 1U, .depth = 1U, .array_size = 1U,
        .last_level = 0U, .nr_samples = 0U, .flags = 0U
    };
    const struct nexus_virtio_gpu_3d_resource_desc index16_description = {
        .target = NEXUS_VIRGL_PIPE_BUFFER,
        .format = 0U,
        .bind = NEXUS_VIRGL_PIPE_BIND_INDEX_BUFFER,
        .width = 6U,
        .height = 1U, .depth = 1U, .array_size = 1U,
        .last_level = 0U, .nr_samples = 0U, .flags = 0U
    };
    const struct nexus_virtio_gpu_3d_resource_desc index32_description = {
        .target = NEXUS_VIRGL_PIPE_BUFFER,
        .format = 0U,
        .bind = NEXUS_VIRGL_PIPE_BIND_INDEX_BUFFER,
        .width = 12U,
        .height = 1U, .depth = 1U, .array_size = 1U,
        .last_level = 0U, .nr_samples = 0U, .flags = 0U
    };
    const struct nexus_virtio_gpu_3d_resource_desc interleaved_vertex_description = {
        .target = NEXUS_VIRGL_PIPE_BUFFER,
        .format = 0U,
        .bind = NEXUS_VIRGL_PIPE_BIND_VERTEX_BUFFER,
        .width = 84U,
        .height = 1U, .depth = 1U, .array_size = 1U,
        .last_level = 0U, .nr_samples = 0U, .flags = 0U
    };
    const uint32_t interleaved_vertices[21U] = {
        /* position.xyz, color.rgba for each vertex */
        0U, 0x3F400000U, 0U,  0U, 0U, 0x3F800000U, 0x3F800000U,
        0xBF400000U, 0xBF400000U, 0U,  0U, 0U, 0x3F800000U, 0x3F800000U,
        0x3F400000U, 0xBF400000U, 0U,  0U, 0U, 0x3F800000U, 0x3F800000U
    };
    static const char interleaved_vertex_shader[] =
        "VERT\n"
        "DCL IN[0]\n"
        "DCL IN[1]\n"
        "DCL OUT[0], POSITION\n"
        "DCL OUT[1], COLOR\n"
        "MOV OUT[0], IN[0]\n"
        "MOV OUT[1], IN[1]\n"
        "END\n";
    static const char interleaved_fragment_shader[] =
        "FRAG\n"
        "DCL IN[0], COLOR\n"
        "DCL OUT[0], COLOR\n"
        "MOV OUT[0], IN[0]\n"
        "END\n";
    const struct nexus_virgl_vertex_element interleaved_elements[2] = {
        {
            .src_offset = 0U, .instance_divisor = 0U,
            .vertex_buffer_index = 0U,
            .src_format = NEXUS_VIRGL_FORMAT_R32G32B32_FLOAT
        },
        {
            .src_offset = 12U, .instance_divisor = 0U,
            .vertex_buffer_index = 0U,
            .src_format = NEXUS_VIRGL_FORMAT_R32G32B32A32_FLOAT
        }
    };
    const uint32_t interleaved_constant[4] = {
        0x3F800000U, 0x3F800000U, 0x3F800000U, 0x3F800000U
    };
    const uint32_t opaque_green[4] = {
        0x00000000U, 0x3F800000U, 0x00000000U, 0x3F800000U
    };
    uint32_t target_id = 0U;
    uint32_t vertex_id = 0U;
    uint32_t index16_id = 0U;
    uint32_t index32_id = 0U;
    uint32_t interleaved_vertex_id = 0U;
    bool pixels_match = false;

    if (!virtio_gpu_3d_resource_create(&target_description, &target_id))
        return false;
    if (!virtio_gpu_3d_clear_rgba32(target_id, opaque_green, NULL))
        goto cleanup;
    if (!virtio_gpu_3d_resource_create(&vertex_description, &vertex_id))
        goto cleanup;
    if (!gpu_resource_upload_triangle_vertices(vertex_id))
        goto cleanup;

    uint8_t pixels[16U * 16U * 4U];
    struct nexus_virtio_gpu_3d_readback_result result = {0};
    if (!virtio_gpu_3d_draw_triangle_rgba32(
            target_id, vertex_id,
            (const uint32_t[4]){
                0x3F800000U, 0U, 0U, 0x3F800000U
            }, NULL) ||
        !virtio_gpu_3d_readback_rgba8(
            target_id, pixels, sizeof(pixels), &result))
        goto cleanup;
    if (result.width != 16U || result.height != 16U ||
        result.pixels_read != 256U || result.row_stride_bytes != 64U)
        goto cleanup;

    /* Clip-space vertices: (0,.75), (-.75,-.75), (.75,-.75). */
    const size_t corner = 0U;
    const size_t centre = (8U * 16U + 8U) * 4U;
    const bool first_draw_matches =
        pixels[corner + 0U] == 0U &&
        pixels[corner + 1U] == 255U &&
        pixels[corner + 2U] == 0U &&
        pixels[corner + 3U] == 255U &&
        pixels[centre + 0U] == 255U &&
        pixels[centre + 1U] == 0U &&
        pixels[centre + 2U] == 0U &&
        pixels[centre + 3U] == 255U;
    if (!first_draw_matches) goto cleanup;

    /*
     * Draw a second color with the same fixed object-handle set. The first
     * draw must have unbound/destroyed all temporary state so the objects can
     * be recreated cleanly in the same Virgl context.
     */
    if (!virtio_gpu_3d_resource_create(&index16_description, &index16_id))
        goto cleanup;
    const uint16_t triangle_indices16[3] = {0U, 1U, 2U};
    if (!virtio_gpu_3d_resource_upload_indices(
            index16_id, triangle_indices16, 3U, 2U) ||
        !virtio_gpu_3d_draw_indexed_triangles_rgba32(
            target_id, vertex_id, index16_id,
            (const uint32_t[4]){
                0U, 0U, 0x3F800000U, 0x3F800000U
            }, NULL))
        goto cleanup;
    result = (struct nexus_virtio_gpu_3d_readback_result){0};
    if (!virtio_gpu_3d_readback_rgba8(
            target_id, pixels, sizeof(pixels), &result))
        goto cleanup;
    if (result.width != 16U || result.height != 16U ||
        result.pixels_read != 256U || result.row_stride_bytes != 64U)
        goto cleanup;
    const bool indexed16_matches =
        pixels[corner + 0U] == 0U &&
        pixels[corner + 1U] == 255U &&
        pixels[corner + 2U] == 0U &&
        pixels[corner + 3U] == 255U &&
        pixels[centre + 0U] == 0U &&
        pixels[centre + 1U] == 0U &&
        pixels[centre + 2U] == 255U &&
        pixels[centre + 3U] == 255U;
    if (!indexed16_matches) goto cleanup;

    if (!virtio_gpu_3d_resource_create(&index32_description, &index32_id))
        goto cleanup;
    const uint32_t triangle_indices32[3] = {0U, 1U, 2U};
    if (!virtio_gpu_3d_resource_upload_indices(
            index32_id, triangle_indices32, 3U, 4U) ||
        !virtio_gpu_3d_draw_indexed_triangles_rgba32(
            target_id, vertex_id, index32_id,
            (const uint32_t[4]){
                0x3F800000U, 0x3F800000U, 0U, 0x3F800000U
            }, NULL))
        goto cleanup;
    result = (struct nexus_virtio_gpu_3d_readback_result){0};
    if (!virtio_gpu_3d_readback_rgba8(
            target_id, pixels, sizeof(pixels), &result))
        goto cleanup;
    if (result.width != 16U || result.height != 16U ||
        result.pixels_read != 256U || result.row_stride_bytes != 64U)
        goto cleanup;

    const bool indexed32_matches =
        pixels[corner + 0U] == 0U &&
        pixels[corner + 1U] == 255U &&
        pixels[corner + 2U] == 0U &&
        pixels[corner + 3U] == 255U &&
        pixels[centre + 0U] == 255U &&
        pixels[centre + 1U] == 255U &&
        pixels[centre + 2U] == 0U &&
        pixels[centre + 3U] == 255U;
    if (!indexed32_matches) goto cleanup;

    /*
     * Exercise two interleaved attributes and caller-supplied TGSI. Position
     * occupies bytes 0..11; color occupies bytes 12..27 in a 28-byte stride.
     * All vertices are blue so the interior pixel must be blue while the
     * exterior remains the green clear.
     */
    if (!virtio_gpu_3d_resource_create(
            &interleaved_vertex_description, &interleaved_vertex_id) ||
        !virtio_gpu_3d_resource_upload(
            interleaved_vertex_id, interleaved_vertices,
            sizeof(interleaved_vertices)) ||
        !virtio_gpu_3d_draw_mesh_tgsi_rgba32(
            target_id, interleaved_vertex_id, 3U, 28U,
            interleaved_elements, 2U,
            interleaved_vertex_shader, interleaved_fragment_shader,
            interleaved_constant, NULL))
        goto cleanup;
    result = (struct nexus_virtio_gpu_3d_readback_result){0};
    if (!virtio_gpu_3d_readback_rgba8(
            target_id, pixels, sizeof(pixels), &result))
        goto cleanup;
    if (result.width != 16U || result.height != 16U ||
        result.pixels_read != 256U || result.row_stride_bytes != 64U)
        goto cleanup;

    pixels_match =
        pixels[corner + 0U] == 0U &&
        pixels[corner + 1U] == 255U &&
        pixels[corner + 2U] == 0U &&
        pixels[corner + 3U] == 255U &&
        pixels[centre + 0U] == 0U &&
        pixels[centre + 1U] == 0U &&
        pixels[centre + 2U] == 255U &&
        pixels[centre + 3U] == 255U;
    if (!pixels_match) goto cleanup;

    /* Repeat the same position+color mesh through the 16-bit index path. */
    if (!virtio_gpu_3d_draw_indexed_mesh_tgsi_rgba32(
            target_id, interleaved_vertex_id, index16_id, 3U, 28U,
            interleaved_elements, 2U,
            interleaved_vertex_shader, interleaved_fragment_shader,
            interleaved_constant, NULL))
        goto cleanup;
    result = (struct nexus_virtio_gpu_3d_readback_result){0};
    if (!virtio_gpu_3d_readback_rgba8(
            target_id, pixels, sizeof(pixels), &result) ||
        result.width != 16U || result.height != 16U ||
        result.pixels_read != 256U || result.row_stride_bytes != 64U)
        goto cleanup;
    pixels_match =
        pixels[centre + 0U] == 0U &&
        pixels[centre + 1U] == 0U &&
        pixels[centre + 2U] == 255U &&
        pixels[centre + 3U] == 255U;
    if (!pixels_match) goto cleanup;

    /* And exercise the 32-bit index path with that same interleaved layout. */
    if (!virtio_gpu_3d_draw_indexed_mesh_tgsi_rgba32(
            target_id, interleaved_vertex_id, index32_id, 3U, 28U,
            interleaved_elements, 2U,
            interleaved_vertex_shader, interleaved_fragment_shader,
            interleaved_constant, NULL))
        goto cleanup;
    result = (struct nexus_virtio_gpu_3d_readback_result){0};
    if (!virtio_gpu_3d_readback_rgba8(
            target_id, pixels, sizeof(pixels), &result) ||
        result.width != 16U || result.height != 16U ||
        result.pixels_read != 256U || result.row_stride_bytes != 64U)
        goto cleanup;
    pixels_match =
        pixels[centre + 0U] == 0U &&
        pixels[centre + 1U] == 0U &&
        pixels[centre + 2U] == 255U &&
        pixels[centre + 3U] == 255U;

cleanup:
    if (interleaved_vertex_id != 0U &&
        !virtio_gpu_3d_resource_destroy(interleaved_vertex_id))
        pixels_match = false;
    if (index32_id != 0U &&
        !virtio_gpu_3d_resource_destroy(index32_id))
        pixels_match = false;
    if (index16_id != 0U &&
        !virtio_gpu_3d_resource_destroy(index16_id))
        pixels_match = false;
    if (vertex_id != 0U &&
        !virtio_gpu_3d_resource_destroy(vertex_id))
        pixels_match = false;
    if (target_id != 0U &&
        !virtio_gpu_3d_resource_destroy(target_id))
        pixels_match = false;
    return pixels_match;
}

bool virtio_gpu_3d_get_info(struct nexus_virtio_gpu_3d_info *info) {
    if (info == NULL) return false;
    *info = (struct nexus_virtio_gpu_3d_info){
        .virgl_feature_negotiated = virgl_feature_negotiated,
        .context_created = virgl_context_created,
        .command_submission_ready = virgl_command_submission_ready,
        .render_readback_verified = virgl_render_readback_verified,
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
        .last_clear_resource_id = virgl_last_clear_resource_id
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
    gpu_virgl_destroy_context();
    virgl_command_submission_ready = false;
    gpu_set_virtio_3d_submission_ready(false, 0U);
    virgl_render_readback_verified = false;
    gpu_set_virtio_3d_render_readback_verified(false);
    active = false;
    if (transport.opened) virtio_pci_fail(&transport);
    serial_write("VIRTIO GPU: disabled; firmware framebuffer fallback selected\r\n");
}

