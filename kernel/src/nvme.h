#ifndef NEXUS_NVME_H
#define NEXUS_NVME_H

#include <stdbool.h>

#include "nvme_health.h"

struct nexus_pci_device;

/* Initializes one NVMe admin queue and issues Identify Controller (read-only). */
bool nvme_identify_probe(const struct nexus_pci_device *device);
/* Returns the most recently decoded standard SMART/Health log for NSID 1. */
bool nvme_get_health_info(struct nexus_nvme_health_info *info);

#endif
