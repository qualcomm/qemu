/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * CPU operations specific to dump
 */

#ifndef DUMP_CPU_OPS_H
#define DUMP_CPU_OPS_H

#include "hw/core/cpu.h"
#include "system/dump-arch.h"

/*
 * struct DumpCPUOps: Dump operations specific to a CPU class
 */
typedef struct DumpCPUOps {
    /**
     * @get_dump_info: fills @info with the endianness, class and architecture.
     * Returns 0 on success, or -1 if the guest memory can't be dumped.
     */
    int (*get_dump_info)(const CPUState *cs, ArchDumpInfo *info,
                         const struct GuestPhysBlockList *guest_phys_blocks);
} DumpCPUOps;

#endif /* DUMP_CPU_OPS_H */
