/*
 * Hexagon TLB QOM Device
 *
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_HEXAGON_TLB_H
#define HW_HEXAGON_TLB_H

#include "hw/core/sysbus.h"
#include "qom/object.h"
#include "exec/hwaddr.h"
#include "exec/mmu-access-type.h"
#include "monitor/hmp.h"
#include "qemu/thread.h"

#define TYPE_HEXAGON_TLB "hexagon-tlb"
OBJECT_DECLARE_SIMPLE_TYPE(HexagonTLBState, HEXAGON_TLB)

/*
 * HSV39 TLB entries, which translate 39-bit virtual addresses, are stored
 * in a separate set of entries that the architecture indexes from 512.
 */
#define HEX_DMA_TLB_OFFSET 512

struct HexagonTLBState {
    SysBusDevice parent_obj;

    /* Legacy (32-bit virtual address) entries */
    uint32_t num_entries;
    uint64_t *entries;
    /* HSV39 entries, at indices HEX_DMA_TLB_OFFSET and up */
    uint32_t dma_entries;
    uint64_t *dma_tlb;
    QemuMutex lock;
};

/*
 * Reduce an index given to tlbr/tlbw to the index of an entry: indices
 * with bit 9 set address the HSV39 entries, if the core has any.
 */
uint32_t hexagon_tlb_wrap_index(HexagonTLBState *tlb, uint32_t index);

typedef struct HexagonTLBMapping {
    uint64_t va;        /* Start of the page, aligned to @size */
    uint64_t pa;        /* Start of the physical page */
    uint64_t size;      /* Page size in bytes */
    uint32_t asid;      /* Valid only when !@global */
    bool global;        /* Entry matches in every ASID */
} HexagonTLBMapping;

bool hexagon_tlb_decode_entry(uint64_t entry, HexagonTLBMapping *mapping);

uint64_t hexagon_tlb_read(HexagonTLBState *tlb, uint32_t index);
uint64_t hexagon_tlb_write(HexagonTLBState *tlb, uint32_t index,
                           uint64_t value);

uint32_t hexagon_tlb_invalidate_asid(HexagonTLBState *tlb, uint32_t asid);

bool hexagon_tlb_find_match(HexagonTLBState *tlb, uint32_t asid,
                            uint32_t VA, MMUAccessType access_type,
                            hwaddr *PA, int *prot, uint64_t *size,
                            int32_t *excp, int *cause_code, int mmu_idx);

uint32_t hexagon_tlb_lookup(HexagonTLBState *tlb, uint32_t asid,
                            uint32_t VA, uint32_t *imprecise_exception,
                            int *cause_code);

/* Probe the HSV39 entries (tlbpp) with a 64-bit virtual address */
uint32_t hexagon_tlb_lookup_extended(HexagonTLBState *tlb, uint32_t asid,
                                     uint64_t VA,
                                     uint32_t *imprecise_exception,
                                     int *cause_code);

int hexagon_tlb_check_overlap(HexagonTLBState *tlb, uint64_t entry,
                              uint64_t index);

void hexagon_tlb_dump(MonitorHMP *hmp, HexagonTLBState *tlb);

bool hexagon_tlb_dump_entry(MonitorHMP *hmp, uint64_t entry, bool extended);

uint32_t hexagon_tlb_get_num_entries(HexagonTLBState *tlb);

uint32_t hexagon_tlb_get_dma_entries(HexagonTLBState *tlb);

#endif /* HW_HEXAGON_TLB_H */
