#include "linux_socket.h"

#include "net.h"
#include "paging.h"
#include "process.h"
#include "timer.h"

#include <stddef.h>
#include <stdint.h>

#define LINUX_AF_INET 2U
#define LINUX_SOCK_STREAM 1U
#define LINUX_SOCK_DGRAM 2U
#define LINUX_SOCK_CLOEXEC 0x80000U
#define LINUX_SOCK_NONBLOCK 0x800U
#define LINUX_IPPROTO_TCP 6U
#define LINUX_IPPROTO_UDP 17U
#define LINUX_MSG_NOSIGNAL 0x4000U
#define LINUX_SOL_SOCKET 1U
#define LINUX_SO_TYPE 3U
#define LINUX_SO_ERROR 4U
#define LINUX_SO_SNDBUF 7U
#define LINUX_SO_RCVBUF 8U
#define LINUX_F_DUPFD 0U
#define LINUX_F_GETFD 1U
#define LINUX_F_SETFD 2U
#define LINUX_F_GETFL 3U
#define LINUX_F_SETFL 4U
#define LINUX_F_DUPFD_CLOEXEC 1030U
#define LINUX_FD_CLOEXEC 1U
#define LINUX_ATOMIC_IO_MAX 4096U
#define LINUX_TCP_CONNECT_TIMEOUT_TICKS 300U
#define LINUX_TCP_RECEIVE_TIMEOUT_TICKS 300U
#define LINUX_UDP_RECEIVE_TIMEOUT_TICKS 300U
#define LINUX_UDP_MAX_PAYLOAD 1400U
#define LINUX_S_IFSOCK 0140000U
#define LINUX_S_IRUSR 0400U
#define LINUX_S_IWUSR 0200U
#define LINUX_EBADF 9LL
#define LINUX_EFAULT 14LL
#define LINUX_EINVAL 22LL
#define LINUX_EMFILE 24LL
#define LINUX_EAGAIN 11LL
#define LINUX_ENOTSOCK 88LL
#define LINUX_EOPNOTSUPP 95LL
#define LINUX_EAFNOSUPPORT 97LL
#define LINUX_EPROTONOSUPPORT 93LL
#define LINUX_ECONNREFUSED 111LL
#define LINUX_ECONNRESET 104LL
#define LINUX_EISCONN 106LL
#define LINUX_ENOTCONN 107LL
#define LINUX_EPIPE 32LL
#define LINUX_ENOPROTOOPT 92LL
#define LINUX_ESPIPE 29LL
#define LINUX_ETIMEDOUT 110LL
#define LINUX_ENETUNREACH 101LL
#define LINUX_EACCES 13LL
#define LINUX_EADDRINUSE 98LL
#define LINUX_EADDRNOTAVAIL 99LL
#define LINUX_EDESTADDRREQ 89LL
#define LINUX_EMSGSIZE 90LL
#define LINUX_ENETDOWN 100LL
#define LINUX_SOCKADDR_IN_SIZE 16U

struct linux_sockaddr_in {
    uint16_t family;
    uint8_t port_be[2];
    uint8_t address[4];
    uint8_t zero[8];
};
_Static_assert(sizeof(struct linux_sockaddr_in) == LINUX_SOCKADDR_IN_SIZE,
               "Linux sockaddr_in ABI must be 16 bytes");

struct linux_socket_description {
    bool used;
    bool connected;
    bool close_on_exec;
    bool bound;
    uint8_t socket_type;
    uint32_t owner_pid;
    uint8_t remote_address[4];
    uint16_t remote_port;
    uint16_t local_port;
};

struct linux_socket_descriptor {
    bool used;
    bool close_on_exec;
    uint8_t description;
};

struct linux_x86_64_stat {
    uint64_t device;
    uint64_t inode;
    uint64_t link_count;
    uint32_t mode;
    uint32_t user_id;
    uint32_t group_id;
    uint32_t pad0;
    uint64_t special_device;
    int64_t size;
    int64_t block_size;
    int64_t blocks;
    int64_t access_seconds;
    uint64_t access_nanoseconds;
    int64_t modify_seconds;
    uint64_t modify_nanoseconds;
    int64_t change_seconds;
    uint64_t change_nanoseconds;
    int64_t reserved[3];
};
_Static_assert(sizeof(struct linux_x86_64_stat) == 144U,
               "Linux x86-64 socket stat ABI must be 144 bytes");

static struct linux_socket_description
    descriptions[NEXUS_LINUX_SOCKET_MAX];
static struct linux_socket_descriptor
    descriptors[NEXUS_LINUX_SOCKET_MAX];
static int32_t active_transport_description = -1;
static uint16_t next_udp_port = 49152U;

static bool resolve_socket(uint64_t descriptor, size_t *descriptor_slot,
                           size_t *description_slot) {
    if (descriptor < NEXUS_LINUX_SOCKET_FD_BASE ||
        descriptor >= NEXUS_LINUX_SOCKET_FD_BASE +
                      NEXUS_LINUX_SOCKET_MAX)
        return false;
    const size_t slot =
        (size_t)(descriptor - NEXUS_LINUX_SOCKET_FD_BASE);
    if (!descriptors[slot].used) return false;
    const size_t description = descriptors[slot].description;
    if (description >= NEXUS_LINUX_SOCKET_MAX ||
        !descriptions[description].used ||
        descriptions[description].owner_pid != process_current_pid())
        return false;
    if (descriptor_slot != NULL) *descriptor_slot = slot;
    if (description_slot != NULL) *description_slot = description;
    return true;
}

static size_t find_free_descriptor(void) {
    for (size_t i = 0U; i < NEXUS_LINUX_SOCKET_MAX; ++i)
        if (!descriptors[i].used) return i;
    return NEXUS_LINUX_SOCKET_MAX;
}

static size_t find_free_description(void) {
    for (size_t i = 0U; i < NEXUS_LINUX_SOCKET_MAX; ++i)
        if (!descriptions[i].used) return i;
    return NEXUS_LINUX_SOCKET_MAX;
}

static size_t description_references(size_t description) {
    size_t references = 0U;
    for (size_t i = 0U; i < NEXUS_LINUX_SOCKET_MAX; ++i)
        if (descriptors[i].used &&
            descriptors[i].description == description)
            ++references;
    return references;
}

bool nexus_linux_socket_is_fd(uint64_t descriptor) {
    size_t description = 0U;
    return resolve_socket(descriptor, NULL, &description);
}

int64_t nexus_linux_socket_create(uint64_t domain, uint64_t type,
                                  uint64_t protocol) {
    if (process_current_pid() == 0U) return -LINUX_EBADF;
    if (domain != LINUX_AF_INET) return -LINUX_EAFNOSUPPORT;

    const uint64_t base_type = type & 0xFU;
    const uint64_t flags = type & ~0xFULL;
    if ((base_type != LINUX_SOCK_STREAM &&
         base_type != LINUX_SOCK_DGRAM) ||
        (flags & ~(uint64_t)(LINUX_SOCK_CLOEXEC |
                             LINUX_SOCK_NONBLOCK)) != 0U)
        return -LINUX_EINVAL;
    if ((base_type == LINUX_SOCK_STREAM &&
         protocol != 0U && protocol != LINUX_IPPROTO_TCP) ||
        (base_type == LINUX_SOCK_DGRAM &&
         protocol != 0U && protocol != LINUX_IPPROTO_UDP))
        return -LINUX_EPROTONOSUPPORT;
    /* The current synchronous stack cannot honour nonblocking connect. */
    if ((flags & LINUX_SOCK_NONBLOCK) != 0U)
        return -LINUX_EOPNOTSUPP;

    const size_t descriptor_slot = find_free_descriptor();
    const size_t description_slot = find_free_description();
    if (descriptor_slot == NEXUS_LINUX_SOCKET_MAX ||
        description_slot == NEXUS_LINUX_SOCKET_MAX)
        return -LINUX_EMFILE;

    descriptions[description_slot] =
        (struct linux_socket_description){
            .used = true,
            .socket_type = (uint8_t)base_type,
            .owner_pid = process_current_pid()
        };
    descriptors[descriptor_slot] =
        (struct linux_socket_descriptor){
            .used = true,
            .close_on_exec = (flags & LINUX_SOCK_CLOEXEC) != 0U,
            .description = (uint8_t)description_slot
        };
    return (int64_t)(NEXUS_LINUX_SOCKET_FD_BASE + descriptor_slot);
}

static bool copy_sockaddr(uint64_t user_address, uint64_t address_length,
                          struct linux_sockaddr_in *address) {
    if (address == NULL || address_length < LINUX_SOCKADDR_IN_SIZE ||
        !paging_copy_from_user(address, user_address, sizeof(*address)))
        return false;
    return true;
}


int64_t nexus_linux_socket_bind(uint64_t descriptor,
                                uint64_t user_address,
                                uint64_t address_length) {
    size_t description_slot = 0U;
    if (!resolve_socket(descriptor, NULL, &description_slot))
        return -LINUX_ENOTSOCK;
    struct linux_socket_description *description =
        &descriptions[description_slot];
    if (description->socket_type != LINUX_SOCK_DGRAM)
        return -LINUX_EOPNOTSUPP;
    if (description->bound) return -LINUX_EINVAL;

    struct linux_sockaddr_in address;
    if (!copy_sockaddr(user_address, address_length, &address))
        return -LINUX_EFAULT;
    if (address.family != LINUX_AF_INET)
        return -LINUX_EAFNOSUPPORT;

    struct nexus_net_info network;
    if (!net_get_info(&network) || !network.ipv4_configured || !network.link_up)
        return -LINUX_ENETDOWN;

    uint8_t address_nonzero = 0U;
    for (size_t i = 0U; i < 4U; ++i) address_nonzero |= address.address[i];
    if (address_nonzero != 0U) {
        bool is_local = true;
        for (size_t i = 0U; i < 4U; ++i) {
            if (address.address[i] != network.ipv4[i]) is_local = false;
        }
        if (!is_local) return -LINUX_EADDRNOTAVAIL;
    }

    const uint16_t requested_port =
        (uint16_t)(((uint16_t)address.port_be[0] << 8) |
                   address.port_be[1]);
    if (requested_port == 0U)
        return udp_assign_ephemeral_port(description_slot);
    if (udp_port_is_used(requested_port, description_slot))
        return -LINUX_EADDRINUSE;

    description->local_port = requested_port;
    description->bound = true;
    return 0;
}


static bool udp_port_is_used(uint16_t port, size_t except_description) {
    for (size_t i = 0U; i < NEXUS_LINUX_SOCKET_MAX; ++i) {
        if (i == except_description || !descriptions[i].used) continue;
        if (descriptions[i].socket_type == LINUX_SOCK_DGRAM &&
            descriptions[i].bound && descriptions[i].local_port == port)
            return true;
    }
    return false;
}

static int64_t udp_assign_ephemeral_port(size_t description_slot) {
    if (description_slot >= NEXUS_LINUX_SOCKET_MAX)
        return -LINUX_EBADF;
    for (uint32_t attempt = 0U; attempt < 16384U; ++attempt) {
        uint16_t candidate = next_udp_port++;
        if (next_udp_port < 49152U) next_udp_port = 49152U;
        if (candidate < 49152U) continue;
        if (udp_port_is_used(candidate, description_slot)) continue;
        descriptions[description_slot].local_port = candidate;
        descriptions[description_slot].bound = true;
        return 0;
    }
    return -LINUX_EADDRINUSE;
}

static int64_t udp_ensure_bound(size_t description_slot) {
    if (description_slot >= NEXUS_LINUX_SOCKET_MAX ||
        !descriptions[description_slot].used)
        return -LINUX_EBADF;
    if (descriptions[description_slot].bound) return 0;
    return udp_assign_ephemeral_port(description_slot);
}

static int64_t udp_send_to(size_t description_slot,
                           const uint8_t destination[4],
                           uint16_t destination_port,
                           uint64_t user_buffer, uint64_t length,
                           uint64_t flags) {
    if (description_slot >= NEXUS_LINUX_SOCKET_MAX ||
        !descriptions[description_slot].used ||
        descriptions[description_slot].socket_type != LINUX_SOCK_DGRAM)
        return -LINUX_ENOTSOCK;
    if (destination == NULL || destination_port == 0U)
        return -LINUX_EDESTADDRREQ;
    if ((flags & ~(uint64_t)LINUX_MSG_NOSIGNAL) != 0U)
        return -LINUX_EOPNOTSUPP;
    if (length > LINUX_UDP_MAX_PAYLOAD) return -LINUX_EMSGSIZE;
    const int64_t bound = udp_ensure_bound(description_slot);
    if (bound < 0) return bound;

    static uint8_t staging[LINUX_UDP_MAX_PAYLOAD];
    if (length != 0U &&
        !paging_copy_from_user(staging, user_buffer, (size_t)length))
        return -LINUX_EFAULT;
    if (!net_udp_send(destination, descriptions[description_slot].local_port,
                      destination_port, staging, (uint16_t)length))
        return -LINUX_EAGAIN;
    return (int64_t)length;
}

static int64_t udp_receive_from(size_t description_slot,
                                uint64_t user_buffer, uint64_t length,
                                uint64_t flags, uint64_t user_address,
                                uint64_t user_address_length) {
    if (description_slot >= NEXUS_LINUX_SOCKET_MAX ||
        !descriptions[description_slot].used ||
        descriptions[description_slot].socket_type != LINUX_SOCK_DGRAM)
        return -LINUX_ENOTSOCK;
    if (flags != 0U) return -LINUX_EOPNOTSUPP;
    if (length != 0U && user_buffer == 0U) return -LINUX_EFAULT;
    const int64_t bound = udp_ensure_bound(description_slot);
    if (bound < 0) return bound;

    uint32_t address_capacity = 0U;
    if (user_address != 0U) {
        if (user_address_length == 0U ||
            !paging_copy_from_user(&address_capacity, user_address_length,
                                   sizeof(address_capacity)) ||
            !paging_user_range_writable(user_address_length,
                                        sizeof(address_capacity)))
            return -LINUX_EFAULT;
        if (address_capacity != 0U &&
            !paging_user_range_writable(
                user_address,
                address_capacity < sizeof(struct linux_sockaddr_in)
                    ? address_capacity : sizeof(struct linux_sockaddr_in)))
            return -LINUX_EFAULT;
    }

    static uint8_t staging[LINUX_UDP_MAX_PAYLOAD];
    const size_t amount = length > sizeof(staging)
        ? sizeof(staging) : (size_t)length;
    const uint64_t start = timer_ticks();
    uint8_t source_address[4] = {0};
    uint16_t source_port = 0U;
    size_t received = 0U;
    for (;;) {
        const uint64_t elapsed = timer_ticks() - start;
        if (elapsed >= LINUX_UDP_RECEIVE_TIMEOUT_TICKS)
            return -LINUX_EAGAIN;
        const uint64_t remaining =
            LINUX_UDP_RECEIVE_TIMEOUT_TICKS - elapsed;
        const enum nexus_udp_receive_result result =
            net_udp_receive_wait(descriptions[description_slot].local_port,
                staging, amount, remaining, source_address,
                &source_port, &received);
        if (result == NEXUS_UDP_RECEIVE_TIMEOUT) return -LINUX_EAGAIN;
        if (result != NEXUS_UDP_RECEIVE_DATA) return -LINUX_ENETDOWN;
        if (descriptions[description_slot].connected) {
            bool peer_matches =
                source_port == descriptions[description_slot].remote_port;
            for (size_t i = 0U; i < 4U && peer_matches; ++i) {
                if (source_address[i] !=
                    descriptions[description_slot].remote_address[i])
                    peer_matches = false;
            }
            if (!peer_matches) continue; /* Ignore unconnected peers. */
        }
        break;
    }

    if (received != 0U &&
        !paging_copy_to_user(user_buffer, staging, received))
        return -LINUX_EFAULT;

    if (user_address != 0U) {
        struct linux_sockaddr_in address = {0};
        address.family = LINUX_AF_INET;
        address.port_be[0] = (uint8_t)(source_port >> 8);
        address.port_be[1] = (uint8_t)source_port;
        for (size_t i = 0U; i < 4U; ++i)
            address.address[i] = source_address[i];
        if (address_capacity != 0U) {
            const size_t copy_length =
                address_capacity < sizeof(address)
                    ? address_capacity : sizeof(address);
            if (!paging_copy_to_user(user_address, &address, copy_length))
                return -LINUX_EFAULT;
        }
        const uint32_t actual_length = sizeof(address);
        if (!paging_copy_to_user(user_address_length, &actual_length,
                                 sizeof(actual_length)))
            return -LINUX_EFAULT;
    }
    return (int64_t)received;
}

int64_t nexus_linux_socket_connect(uint64_t descriptor,
                                   uint64_t user_address,
                                   uint64_t address_length) {
    size_t description_slot = 0U;
    if (!resolve_socket(descriptor, NULL, &description_slot))
        return -LINUX_ENOTSOCK;
    struct linux_socket_description *description =
        &descriptions[description_slot];
    if (description->connected) return -LINUX_EISCONN;

    struct linux_sockaddr_in address;
    if (!copy_sockaddr(user_address, address_length, &address))
        return -LINUX_EFAULT;
    if (address.family != LINUX_AF_INET)
        return -LINUX_EAFNOSUPPORT;

    const uint16_t port =
        (uint16_t)(((uint16_t)address.port_be[0] << 8) |
                   address.port_be[1]);
    uint8_t nonzero = 0U;
    for (size_t i = 0U; i < 4U; ++i) nonzero |= address.address[i];
    if (port == 0U || nonzero == 0U) return -LINUX_EINVAL;

    if (description->socket_type == LINUX_SOCK_DGRAM) {
        const int64_t bound = udp_ensure_bound(description_slot);
        if (bound < 0) return bound;
        description->remote_port = port;
        for (size_t i = 0U; i < 4U; ++i)
            description->remote_address[i] = address.address[i];
        description->connected = true;
        return 0;
    }
    if (description->socket_type != LINUX_SOCK_STREAM)
        return -LINUX_EOPNOTSUPP;
    if (active_transport_description >= 0)
        return -LINUX_EOPNOTSUPP;

    active_transport_description = (int32_t)description_slot;
    if (!net_tcp_connect(address.address, port,
                         LINUX_TCP_CONNECT_TIMEOUT_TICKS)) {
        active_transport_description = -1;
        return -LINUX_ETIMEDOUT;
    }
    description->remote_port = port;
    for (size_t i = 0U; i < 4U; ++i)
        description->remote_address[i] = address.address[i];
    description->connected = true;
    return 0;
}

int64_t nexus_linux_socket_send(uint64_t descriptor, uint64_t user_buffer,
                                uint64_t length, uint64_t flags) {
    size_t description_slot = 0U;
    if (!resolve_socket(descriptor, NULL, &description_slot))
        return -LINUX_ENOTSOCK;
    if (descriptions[description_slot].socket_type == LINUX_SOCK_DGRAM) {
        if (!descriptions[description_slot].connected)
            return -LINUX_ENOTCONN;
        return udp_send_to(description_slot,
            descriptions[description_slot].remote_address,
            descriptions[description_slot].remote_port,
            user_buffer, length, flags);
    }
    if (!descriptions[description_slot].connected ||
        active_transport_description != (int32_t)description_slot)
        return -LINUX_ENOTCONN;
    if ((flags & ~(uint64_t)LINUX_MSG_NOSIGNAL) != 0U)
        return -LINUX_EOPNOTSUPP;
    if (length == 0U) return 0;

    static uint8_t staging[LINUX_ATOMIC_IO_MAX];
    const size_t amount = length > sizeof(staging)
        ? sizeof(staging) : (size_t)length;
    if (!paging_copy_from_user(staging, user_buffer, amount))
        return -LINUX_EFAULT;
    if (!net_tcp_send(staging, (uint16_t)amount))
        return -LINUX_EPIPE;
    return (int64_t)amount;
}

int64_t nexus_linux_socket_recv(uint64_t descriptor, uint64_t user_buffer,
                                uint64_t length, uint64_t flags) {
    size_t description_slot = 0U;
    if (!resolve_socket(descriptor, NULL, &description_slot))
        return -LINUX_ENOTSOCK;
    if (descriptions[description_slot].socket_type == LINUX_SOCK_DGRAM)
        return udp_receive_from(description_slot, user_buffer, length,
                                 flags, 0U, 0U);
    if (!descriptions[description_slot].connected ||
        active_transport_description != (int32_t)description_slot)
        return -LINUX_ENOTCONN;
    if (flags != 0U) return -LINUX_EOPNOTSUPP;
    if (length == 0U) return 0;

    static uint8_t staging[LINUX_ATOMIC_IO_MAX];
    const size_t amount = length > sizeof(staging)
        ? sizeof(staging) : (size_t)length;
    if (!paging_user_range_writable(user_buffer, amount))
        return -LINUX_EFAULT;

    size_t received = 0U;
    const enum nexus_tcp_receive_result result = net_tcp_receive_wait(
        staging, amount, LINUX_TCP_RECEIVE_TIMEOUT_TICKS, &received);
    if (result == NEXUS_TCP_RECEIVE_TIMEOUT) return -LINUX_EAGAIN;
    if (result == NEXUS_TCP_RECEIVE_EOF) return 0;
    if (result != NEXUS_TCP_RECEIVE_DATA) return -LINUX_ECONNRESET;
    return paging_copy_to_user(user_buffer, staging, received)
        ? (int64_t)received : -LINUX_EFAULT;
}

struct linux_socket_iovec {
    uint64_t base;
    uint64_t length;
};
#define LINUX_SOCKET_IOV_MAX 16U

static bool copy_iovec_array(uint64_t user_iov, uint64_t iov_count,
                             struct linux_socket_iovec entries[LINUX_SOCKET_IOV_MAX]) {
    if (iov_count > LINUX_SOCKET_IOV_MAX ||
        iov_count == 0U ||
        !paging_copy_from_user(entries, user_iov,
            (size_t)iov_count * sizeof(entries[0])))
        return false;
    return true;
}

int64_t nexus_linux_socket_writev(uint64_t descriptor, uint64_t user_iov,
                                  uint64_t iov_count) {
    struct linux_socket_iovec entries[LINUX_SOCKET_IOV_MAX];
    if (!copy_iovec_array(user_iov, iov_count, entries))
        return -LINUX_EINVAL;
    uint64_t total = 0U;
    for (uint64_t i = 0U; i < iov_count; ++i) {
        if (entries[i].length > UINT64_MAX - total)
            return -LINUX_EINVAL;
        total += entries[i].length;
    }
    if (total == 0U) return 0;

    size_t description_slot = 0U;
    if (!resolve_socket(descriptor, NULL, &description_slot))
        return -LINUX_ENOTSOCK;
    if (descriptions[description_slot].socket_type == LINUX_SOCK_DGRAM) {
        if (total > LINUX_UDP_MAX_PAYLOAD) return -LINUX_EMSGSIZE;
        static uint8_t datagram[LINUX_UDP_MAX_PAYLOAD];
        uint64_t offset = 0U;
        for (uint64_t i = 0U; i < iov_count; ++i) {
            if (entries[i].length == 0U) continue;
            if (!paging_copy_from_user(datagram + offset,
                    entries[i].base, (size_t)entries[i].length))
                return -LINUX_EFAULT;
            offset += entries[i].length;
        }
        return nexus_linux_socket_send(
            descriptor, (uint64_t)(uintptr_t)datagram, total, 0U);
    }

    uint64_t written = 0U;
    for (uint64_t i = 0U; i < iov_count; ++i) {
        uint64_t offset = 0U;
        while (offset < entries[i].length) {
            const uint64_t amount = entries[i].length - offset;
            const int64_t sent = nexus_linux_socket_send(
                descriptor, entries[i].base + offset, amount, 0U);
            if (sent < 0) return written != 0U ? (int64_t)written : sent;
            if (sent == 0) return (int64_t)written;
            offset += (uint64_t)sent;
            written += (uint64_t)sent;
        }
    }
    return (int64_t)written;
}

int64_t nexus_linux_socket_readv(uint64_t descriptor, uint64_t user_iov,
                                 uint64_t iov_count) {
    struct linux_socket_iovec entries[LINUX_SOCKET_IOV_MAX];
    if (!copy_iovec_array(user_iov, iov_count, entries))
        return -LINUX_EINVAL;
    uint64_t total = 0U;
    for (uint64_t i = 0U; i < iov_count; ++i) {
        if (entries[i].length > UINT64_MAX - total)
            return -LINUX_EINVAL;
        total += entries[i].length;
    }
    if (total == 0U) return 0;

    size_t description_slot = 0U;
    if (!resolve_socket(descriptor, NULL, &description_slot))
        return -LINUX_ENOTSOCK;
    if (descriptions[description_slot].socket_type == LINUX_SOCK_DGRAM) {
        static uint8_t datagram[LINUX_UDP_MAX_PAYLOAD];
        const size_t capacity = total > sizeof(datagram)
            ? sizeof(datagram) : (size_t)total;
        const int64_t amount = nexus_linux_socket_recv(
            descriptor, (uint64_t)(uintptr_t)datagram, capacity, 0U);
        if (amount <= 0) return amount;
        uint64_t offset = 0U;
        uint64_t remaining = (uint64_t)amount;
        for (uint64_t i = 0U; i < iov_count && remaining != 0U; ++i) {
            const size_t copied = entries[i].length < remaining
                ? (size_t)entries[i].length : (size_t)remaining;
            if (copied != 0U &&
                !paging_copy_to_user(entries[i].base, datagram + offset,
                                     copied))
                return -LINUX_EFAULT;
            offset += copied;
            remaining -= copied;
        }
        return amount;
    }

    uint64_t received = 0U;
    for (uint64_t i = 0U; i < iov_count; ++i) {
        if (entries[i].length == 0U) continue;
        const int64_t amount = nexus_linux_socket_recv(
            descriptor, entries[i].base, entries[i].length, 0U);
        if (amount < 0) return received != 0U ? (int64_t)received : amount;
        if (amount == 0) break;
        received += (uint64_t)amount;
        if ((uint64_t)amount < entries[i].length) break;
    }
    return (int64_t)received;
}

int64_t nexus_linux_socket_sendto(uint64_t descriptor, uint64_t user_buffer,
                                  uint64_t length, uint64_t flags,
                                  uint64_t user_address,
                                  uint64_t address_length) {
    size_t description_slot = 0U;
    if (!resolve_socket(descriptor, NULL, &description_slot))
        return -LINUX_ENOTSOCK;
    if (descriptions[description_slot].socket_type == LINUX_SOCK_DGRAM) {
        uint8_t address_bytes[4];
        uint16_t port = 0U;
        if (user_address != 0U) {
            struct linux_sockaddr_in address;
            if (!copy_sockaddr(user_address, address_length, &address))
                return -LINUX_EFAULT;
            if (address.family != LINUX_AF_INET)
                return -LINUX_EAFNOSUPPORT;
            port = (uint16_t)(((uint16_t)address.port_be[0] << 8) |
                              address.port_be[1]);
            for (size_t i = 0U; i < 4U; ++i)
                address_bytes[i] = address.address[i];
        } else {
            if (!descriptions[description_slot].connected)
                return -LINUX_EDESTADDRREQ;
            port = descriptions[description_slot].remote_port;
            for (size_t i = 0U; i < 4U; ++i)
                address_bytes[i] =
                    descriptions[description_slot].remote_address[i];
        }
        return udp_send_to(description_slot, address_bytes, port,
                           user_buffer, length, flags);
    }
    if (user_address != 0U) {
        size_t description_slot = 0U;
        if (!resolve_socket(descriptor, NULL, &description_slot))
            return -LINUX_ENOTSOCK;
        struct linux_sockaddr_in address;
        if (!copy_sockaddr(user_address, address_length, &address))
            return -LINUX_EFAULT;
        const struct linux_socket_description *description =
            &descriptions[description_slot];
        if (!description->connected || address.family != LINUX_AF_INET)
            return -LINUX_EISCONN;
        const uint16_t port =
            (uint16_t)(((uint16_t)address.port_be[0] << 8) |
                       address.port_be[1]);
        if (port != description->remote_port) return -LINUX_EISCONN;
        for (size_t i = 0U; i < 4U; ++i)
            if (address.address[i] != description->remote_address[i])
                return -LINUX_EISCONN;
    }
    return nexus_linux_socket_send(descriptor, user_buffer, length, flags);
}

int64_t nexus_linux_socket_recvfrom(uint64_t descriptor,
                                    uint64_t user_buffer, uint64_t length,
                                    uint64_t flags, uint64_t user_address,
                                    uint64_t user_address_length) {
    size_t description_slot = 0U;
    if (!resolve_socket(descriptor, NULL, &description_slot))
        return -LINUX_ENOTSOCK;
    if (descriptions[description_slot].socket_type == LINUX_SOCK_DGRAM)
        return udp_receive_from(description_slot, user_buffer, length,
                                 flags, user_address, user_address_length);

    uint32_t address_capacity = 0U;
    if (user_address != 0U) {
        if (user_address_length == 0U ||
            !paging_copy_from_user(&address_capacity,
                                   user_address_length,
                                   sizeof(address_capacity)))
            return -LINUX_EFAULT;
        if (address_capacity != 0U &&
            !paging_user_range_writable(user_address, sizeof(struct linux_sockaddr_in)))
            return -LINUX_EFAULT;
        if (!paging_user_range_writable(user_address_length,
                                        sizeof(address_capacity)))
            return -LINUX_EFAULT;
    }

    const int64_t received = nexus_linux_socket_recv(
        descriptor, user_buffer, length, flags);
    if (received <= 0 || user_address == 0U) return received;

    struct linux_sockaddr_in address = {0};
    address.family = LINUX_AF_INET;
    address.port_be[0] =
        (uint8_t)(descriptions[description_slot].remote_port >> 8);
    address.port_be[1] =
        (uint8_t)descriptions[description_slot].remote_port;
    for (size_t i = 0U; i < 4U; ++i)
        address.address[i] =
            descriptions[description_slot].remote_address[i];
    if (address_capacity != 0U) {
        size_t amount = address_capacity < sizeof(address)
            ? address_capacity : sizeof(address);
        if (!paging_copy_to_user(user_address, &address, amount))
            return -LINUX_EFAULT;
    }
    const uint32_t actual_length = sizeof(address);
    return paging_copy_to_user(user_address_length, &actual_length,
                               sizeof(actual_length))
        ? received : -LINUX_EFAULT;
}

static void release_socket_description(size_t description_slot) {
    if (description_slot >= NEXUS_LINUX_SOCKET_MAX) return;
    struct linux_socket_description *description =
        &descriptions[description_slot];
    if (!description->used) return;
    if (active_transport_description == (int32_t)description_slot) {
        net_tcp_close();
        active_transport_description = -1;
    }
    *description = (struct linux_socket_description){0};
}

int64_t nexus_linux_socket_close(uint64_t descriptor) {
    size_t descriptor_slot = 0U;
    size_t description_slot = 0U;
    if (!resolve_socket(descriptor, &descriptor_slot, &description_slot))
        return -LINUX_ENOTSOCK;
    descriptors[descriptor_slot] =
        (struct linux_socket_descriptor){0};
    if (description_references(description_slot) == 0U)
        release_socket_description(description_slot);
    return 0;
}

int64_t nexus_linux_socket_dup(uint64_t old_descriptor) {
    size_t description_slot = 0U;
    if (!resolve_socket(old_descriptor, NULL, &description_slot))
        return -LINUX_ENOTSOCK;
    const size_t new_slot = find_free_descriptor();
    if (new_slot == NEXUS_LINUX_SOCKET_MAX) return -LINUX_EMFILE;
    descriptors[new_slot] = (struct linux_socket_descriptor){
        .used = true,
        .close_on_exec = false,
        .description = (uint8_t)description_slot
    };
    return (int64_t)(NEXUS_LINUX_SOCKET_FD_BASE + new_slot);
}

int64_t nexus_linux_socket_dup2(uint64_t old_descriptor,
                                uint64_t new_descriptor,
                                bool close_on_exec,
                                bool same_is_success) {
    size_t old_description = 0U;
    if (!resolve_socket(old_descriptor, NULL, &old_description))
        return -LINUX_ENOTSOCK;
    if (new_descriptor == old_descriptor)
        return same_is_success ? (int64_t)new_descriptor : -LINUX_EINVAL;
    if (new_descriptor < NEXUS_LINUX_SOCKET_FD_BASE ||
        new_descriptor >= NEXUS_LINUX_SOCKET_FD_BASE +
                          NEXUS_LINUX_SOCKET_MAX)
        return -LINUX_EOPNOTSUPP;

    const size_t new_slot =
        (size_t)(new_descriptor - NEXUS_LINUX_SOCKET_FD_BASE);
    if (descriptors[new_slot].used)
        (void)nexus_linux_socket_close(new_descriptor);
    descriptors[new_slot] = (struct linux_socket_descriptor){
        .used = true,
        .close_on_exec = close_on_exec,
        .description = (uint8_t)old_description
    };
    return (int64_t)new_descriptor;
}

int64_t nexus_linux_socket_fcntl(uint64_t descriptor, uint64_t command,
                                 uint64_t argument) {
    size_t descriptor_slot = 0U;
    if (!resolve_socket(descriptor, &descriptor_slot, NULL))
        return -LINUX_ENOTSOCK;

    switch ((uint32_t)command) {
        case LINUX_F_GETFD:
            return descriptors[descriptor_slot].close_on_exec
                ? LINUX_FD_CLOEXEC : 0;
        case LINUX_F_SETFD:
            if ((argument & ~(uint64_t)LINUX_FD_CLOEXEC) != 0U)
                return -LINUX_EINVAL;
            descriptors[descriptor_slot].close_on_exec =
                (argument & LINUX_FD_CLOEXEC) != 0U;
            return 0;
        case LINUX_F_GETFL:
            return 2; /* O_RDWR; sockets are never opened nonblocking here. */
        case LINUX_F_SETFL:
            return argument == 0U ? 0 : -LINUX_EOPNOTSUPP;
        case LINUX_F_DUPFD:
        case LINUX_F_DUPFD_CLOEXEC: {
            if ((int64_t)argument < 0) return -LINUX_EINVAL;
            if (argument > NEXUS_LINUX_SOCKET_FD_BASE +
                           NEXUS_LINUX_SOCKET_MAX - 1U)
                return -LINUX_EMFILE;
            size_t new_slot = argument <= NEXUS_LINUX_SOCKET_FD_BASE
                ? 0U
                : (size_t)(argument - NEXUS_LINUX_SOCKET_FD_BASE);
            while (new_slot < NEXUS_LINUX_SOCKET_MAX &&
                   descriptors[new_slot].used)
                ++new_slot;
            if (new_slot >= NEXUS_LINUX_SOCKET_MAX)
                return -LINUX_EMFILE;
            const size_t description_slot =
                descriptors[descriptor_slot].description;
            descriptors[new_slot] = (struct linux_socket_descriptor){
                .used = true,
                .close_on_exec = command == LINUX_F_DUPFD_CLOEXEC,
                .description = (uint8_t)description_slot
            };
            return (int64_t)(NEXUS_LINUX_SOCKET_FD_BASE + new_slot);
        }
        default:
            return -LINUX_EOPNOTSUPP;
    }
}

int64_t nexus_linux_socket_fstat(uint64_t descriptor, uint64_t user_stat) {
    if (!nexus_linux_socket_is_fd(descriptor)) return -LINUX_EBADF;
    const struct linux_x86_64_stat value = {
        .device = 2U,
        .inode = descriptor,
        .link_count = 1U,
        .mode = LINUX_S_IFSOCK | LINUX_S_IRUSR | LINUX_S_IWUSR,
        .user_id = 0U,
        .group_id = 0U,
        .special_device = 0U,
        .size = 0,
        .block_size = 4096,
        .blocks = 0
    };
    return paging_copy_to_user(user_stat, &value, sizeof(value))
        ? 0 : -LINUX_EFAULT;
}

int64_t nexus_linux_socket_getsockopt(uint64_t descriptor, uint64_t level,
                                      uint64_t option, uint64_t user_value,
                                      uint64_t user_length) {
    size_t description_slot = 0U;
    if (!resolve_socket(descriptor, NULL, &description_slot))
        return -LINUX_ENOTSOCK;
    if (level != LINUX_SOL_SOCKET) return -LINUX_ENOPROTOOPT;

    int32_t value = 0;
    switch ((uint32_t)option) {
        case LINUX_SO_TYPE:
            value = (int32_t)descriptions[description_slot].socket_type;
            break;
        case LINUX_SO_ERROR:
            value = (descriptions[description_slot].socket_type ==
                         LINUX_SOCK_DGRAM ||
                     descriptions[description_slot].connected)
                ? 0 : (int32_t)LINUX_ENOTCONN;
            break;
        case LINUX_SO_SNDBUF:
        case LINUX_SO_RCVBUF: value = (int32_t)LINUX_ATOMIC_IO_MAX; break;
        default: return -LINUX_ENOPROTOOPT;
    }

    uint32_t supplied_length = 0U;
    if (!paging_copy_from_user(&supplied_length, user_length,
                               sizeof(supplied_length)) ||
        !paging_user_range_writable(user_length, sizeof(supplied_length)))
        return -LINUX_EFAULT;
    if (supplied_length < sizeof(value)) return -LINUX_EINVAL;
    if (!paging_copy_to_user(user_value, &value, sizeof(value)))
        return -LINUX_EFAULT;
    supplied_length = sizeof(value);
    return paging_copy_to_user(user_length, &supplied_length,
                               sizeof(supplied_length))
        ? 0 : -LINUX_EFAULT;
}
int64_t nexus_linux_socket_setsockopt(uint64_t descriptor, uint64_t level,
                                      uint64_t option, uint64_t user_value,
                                      uint64_t value_length) {
    (void)user_value;
    (void)value_length;
    if (!nexus_linux_socket_is_fd(descriptor)) return -LINUX_ENOTSOCK;
    if (level != LINUX_SOL_SOCKET) return -LINUX_ENOPROTOOPT;
    (void)option;
    return -LINUX_EOPNOTSUPP;
}

void nexus_linux_socket_process_remove(uint32_t pid) {
    if (pid == 0U) return;
    bool remove_description[NEXUS_LINUX_SOCKET_MAX] = {false};
    for (size_t i = 0U; i < NEXUS_LINUX_SOCKET_MAX; ++i) {
        if (descriptions[i].used && descriptions[i].owner_pid == pid) {
            remove_description[i] = true;
            release_socket_description(i);
        }
    }
    for (size_t i = 0U; i < NEXUS_LINUX_SOCKET_MAX; ++i) {
        if (descriptors[i].used &&
            descriptors[i].description < NEXUS_LINUX_SOCKET_MAX &&
            remove_description[descriptors[i].description])
            descriptors[i] = (struct linux_socket_descriptor){0};
    }
}

