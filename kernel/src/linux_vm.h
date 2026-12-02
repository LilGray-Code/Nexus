#ifndef NEXUS_LINUX_VM_H
#define NEXUS_LINUX_VM_H

#include <stdbool.h>
#include <stdint.h>

#define NEXUS_LINUX_PROT_NONE  0x0U
#define NEXUS_LINUX_PROT_READ  0x1U
#define NEXUS_LINUX_PROT_WRITE 0x2U
#define NEXUS_LINUX_PROT_EXEC  0x4U

#define NEXUS_LINUX_MAP_PRIVATE   0x02U
#define NEXUS_LINUX_MAP_ANONYMOUS 0x20U
#define NEXUS_LINUX_MAP_NORESERVE 0x4000U

/* Attach dynamic VM state to a loaded process before it can enter ring 3. */
bool nexus_linux_vm_process_init(uint32_t pid, uint64_t address_space,
                                 uint64_t initial_break);
void nexus_linux_vm_process_remove(uint32_t pid);

/* Linux x86-64 syscall-compatible VM subset; return -errno on mmap errors. */
int64_t nexus_linux_vm_mmap(uint64_t address, uint64_t length,
                            uint64_t protection, uint64_t flags,
                            uint64_t descriptor, uint64_t offset);
int64_t nexus_linux_vm_munmap(uint64_t address, uint64_t length);
int64_t nexus_linux_vm_mprotect(uint64_t address, uint64_t length,
                                uint64_t protection);
/* Linux brk returns the current break on both success and failure. */
uint64_t nexus_linux_vm_brk(uint64_t requested_break);

#endif
