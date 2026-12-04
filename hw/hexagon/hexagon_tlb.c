/*
 * Hexagon TLB QOM Device
 *
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/lockable.h"
#include "hw/hexagon/hexagon_tlb.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/resettable.h"
#include "migration/vmstate.h"
#include "monitor/monitor.h"
#include "monitor/hmp.h"
#include "qapi/error.h"
#include "exec/page-protection.h"
#include "exec/target_page.h"
#include "target/hexagon/cpu.h"
#include "target/hexagon/cpu_bits.h"

/* PTE (TLB entry) field extraction */
#define GET_PTE_PPD(entry)   extract64((entry),  0, 24)
#define GET_PTE_C(entry)     extract64((entry), 24,  4)
#define GET_PTE_U(entry)     extract64((entry), 28,  1)
#define GET_PTE_R(entry)     extract64((entry), 29,  1)
#define GET_PTE_W(entry)     extract64((entry), 30,  1)
#define GET_PTE_X(entry)     extract64((entry), 31,  1)
#define GET_PTE_VPN(entry)   extract64((entry), 32, 20)
#define GET_PTE_ASID(entry)  extract64((entry), 52,  7)
#define GET_PTE_ATR0(entry)  extract64((entry), 59,  1)
#define GET_PTE_ATR1(entry)  extract64((entry), 60,  1)
#define GET_PTE_PA35(entry)  extract64((entry), 61,  1)
#define GET_PTE_HSV39(entry) extract64((entry), 27,  1)
#define GET_PTE_PA43(entry)  extract64((entry), 61,  1)
#define GET_PTE_PA4544(entry) extract64((entry), 59, 2)
/* HSV39 virtual page: VA[38:20], the top bit of the field is reserved */
#define GET_PTE_HSV39_VPN(entry) extract64((entry), 32, 19)
#define GET_PTE_G(entry)     extract64((entry), 62,  1)
#define GET_PTE_V(entry)     extract64((entry), 63,  1)

/*
 * Which kind of entry a slot holds depends on the table that it is in, not on
 * TLB[27]: the legacy table is indexed below HEX_DMA_TLB_OFFSET, and in a
 * legacy entry bit 27 is only part of the cacheability bits that tlbr reads
 * back.  The entry is written to the slot as it is, and decoded as the kind
 * of its table.
 */
static inline uint64_t hex_tlb_as_kind(uint64_t entry, bool extended)
{
    return deposit64(entry, 27, 1, extended);
}

/* PPD (physical page descriptor) */
static inline uint64_t GET_PPD(uint64_t entry)
{
    if (GET_PTE_HSV39(entry)) {
        return GET_PTE_PPD(entry) | (GET_PTE_PA43(entry) << 24) |
               (GET_PTE_PA4544(entry) << 25);
    }
    return GET_PTE_PPD(entry) | (GET_PTE_PA35(entry) << 24);
}

#define NO_ASID      (1 << 8)

typedef enum {
    PGSIZE_4K,
    PGSIZE_16K,
    PGSIZE_64K,
    PGSIZE_256K,
    PGSIZE_1M,
    PGSIZE_4M,
    PGSIZE_16M,
    PGSIZE_64M,
    PGSIZE_256M,
    PGSIZE_1G,
    /* HSV39 entries have pages of up to 64G */
    PGSIZE_4G,
    PGSIZE_16G,
    PGSIZE_64G,
    NUM_PGSIZE_TYPES
} tlb_pgsize_t;

#define NUM_LEGACY_PGSIZE_TYPES (PGSIZE_1G + 1)

/* HSV39 pages start at 1M; the size field is PPD[8:0] */
#define HSV39_PGSIZE_FIELD_BITS 9

static const uint64_t encmask_2_mask[] = {
    0x0fffLL,                           /* 4k,   0000 */
    0x3fffLL,                           /* 16k,  0001 */
    0xffffLL,                           /* 64k,  0010 */
    0x3ffffLL,                          /* 256k, 0011 */
    0xfffffLL,                          /* 1m,   0100 */
    0x3fffffLL,                         /* 4m,   0101 */
    0xffffffLL,                         /* 16m,  0110 */
    0x3ffffffLL,                        /* 64m,  0111 */
    0xfffffffLL,                        /* 256m, 1000 */
    0x3fffffffLL,                       /* 1g,   1001 */
    0xffffffffLL,                       /* 4g,   1010 */
    0x3ffffffffLL,                      /* 16g,  1011 */
    0xfffffffffLL,                      /* 64g,  1100 */
};

/*
 * The page size is encoded as the position of the lowest set bit of
 * PPD[9:0].  Bits outside that field belong to the cacheability and
 * permission fields and must not take part in the decode.  An all-zero
 * field denotes the smallest page, matching get_pgsize() in the reference
 * simulator.
 */
#define PGSIZE_FIELD_MASK ((1 << NUM_LEGACY_PGSIZE_TYPES) - 1)

/*
 * An HSV39 entry encodes its size the same way, but its smallest page is
 * 1M and its field is nine bits wide.
 */
static inline tlb_pgsize_t hex_tlb_pgsize_type(uint64_t entry)
{
    if (GET_PTE_HSV39(entry)) {
        uint32_t field = GET_PTE_PPD(entry) &
                         ((1 << HSV39_PGSIZE_FIELD_BITS) - 1);

        return field == 0 ? PGSIZE_1M : PGSIZE_1M + ctz32(field);
    } else {
        uint32_t field = GET_PTE_PPD(entry) & PGSIZE_FIELD_MASK;

        if (field == 0) {
            return PGSIZE_4K;
        }
        return ctz32(field);
    }
}

static inline uint64_t hex_tlb_page_size_bytes(uint64_t entry)
{
    return 1ull << (qemu_target_page_bits() + 2 * hex_tlb_pgsize_type(entry));
}

static inline uint64_t hex_tlb_phys_page_num(uint64_t entry)
{
    uint32_t ppd = GET_PPD(entry);
    return ppd >> 1;
}

static inline uint64_t hex_tlb_phys_addr(uint64_t entry)
{
    uint64_t pagemask = encmask_2_mask[hex_tlb_pgsize_type(entry)];
    uint64_t pagenum = hex_tlb_phys_page_num(entry);
    /* An HSV39 entry holds PA[45:20], a legacy entry PA[..:12] */
    unsigned shift = GET_PTE_HSV39(entry) ? 20 : qemu_target_page_bits();
    uint64_t PA = (pagenum << shift) & (~pagemask);
    return PA;
}

static inline uint64_t hex_tlb_virt_addr(uint64_t entry)
{
    if (GET_PTE_HSV39(entry)) {
        return GET_PTE_HSV39_VPN(entry) << 20;
    }
    return (uint64_t)GET_PTE_VPN(entry) << qemu_target_page_bits();
}

#ifdef CONFIG_HMP
static const char *pgsize_str[NUM_PGSIZE_TYPES] = {
    "4K",
    "16K",
    "64K",
    "256K",
    "1M",
    "4M",
    "16M",
    "64M",
    "256M",
    "1G",
    "4G",
    "16G",
    "64G",
};

bool hexagon_tlb_dump_entry(MonitorHMP *hmp, uint64_t raw_entry,
                            bool extended)
{
    uint64_t entry = hex_tlb_as_kind(raw_entry, extended);

    if (GET_PTE_V(entry)) {
        uint64_t PA = hex_tlb_phys_addr(entry);
        uint64_t VA = hex_tlb_virt_addr(entry);
        monitor_hmp_printf(hmp, "0x%016" PRIx64 ": ", raw_entry);
        monitor_hmp_printf(hmp, "V:%" PRId64 " G:%" PRId64
                           " A1:%" PRId64 " A0:%" PRId64,
                           GET_PTE_V(entry),
                           GET_PTE_G(entry),
                           GET_PTE_ATR1(entry),
                           GET_PTE_ATR0(entry));
        monitor_hmp_printf(hmp, " ASID:0x%02" PRIx64 " VA:0x%08" PRIx64,
                           GET_PTE_ASID(entry), VA);
        if (GET_PTE_HSV39(entry)) {
            monitor_hmp_printf(hmp, " HSV39");
        }
        monitor_hmp_printf(hmp,
                           " X:%" PRId64 " W:%" PRId64 " R:%" PRId64
                           " U:%" PRId64 " C:%" PRId64,
                           GET_PTE_X(entry),
                           GET_PTE_W(entry),
                           GET_PTE_R(entry),
                           GET_PTE_U(entry),
                           GET_PTE_C(entry));
        monitor_hmp_printf(hmp, " PA:0x%09" PRIx64 " SZ:%s (0x%" PRIx64 ")",
                           PA, pgsize_str[hex_tlb_pgsize_type(entry)],
                           hex_tlb_page_size_bytes(entry));
        monitor_hmp_printf(hmp, "\n");
        return true;
    }

    /* Not valid */
    return false;
}

void hexagon_tlb_dump(MonitorHMP *hmp, HexagonTLBState *tlb)
{
    QEMU_LOCK_GUARD(&tlb->lock);
    for (uint32_t i = 0; i < tlb->num_entries; i++) {
        hexagon_tlb_dump_entry(hmp, tlb->entries[i], false);
    }
    for (uint32_t i = 0; i < tlb->dma_entries; i++) {
        hexagon_tlb_dump_entry(hmp, tlb->dma_tlb[i], true);
    }
}
#endif

/*
 * HSV39 entries translate 39-bit virtual addresses, so they can only match
 * a 64-bit probe, and a 32-bit address can only match a legacy entry.
 */
static inline bool hex_tlb_entry_match_noperm(uint64_t entry, uint32_t asid,
                                              uint64_t VA, bool extended)
{
    if (GET_PTE_V(entry) && GET_PTE_HSV39(entry) == extended) {
        if (GET_PTE_G(entry)) {
            /* Global entry - ignore ASID */
        } else if (asid != NO_ASID) {
            uint32_t tlb_asid = GET_PTE_ASID(entry);
            if (tlb_asid != asid) {
                return false;
            }
        }

        uint64_t page_size = hex_tlb_page_size_bytes(entry);
        uint64_t page_start =
            ROUND_DOWN(hex_tlb_virt_addr(entry), page_size);
        if (page_start <= VA && VA < page_start + page_size) {
            return true;
        }
    }
    return false;
}

static inline void hex_tlb_entry_get_perm(uint64_t entry,
                                          MMUAccessType access_type,
                                          int mmu_idx, int *prot,
                                          int32_t *excp, int *cause_code)
{
    bool perm_x = GET_PTE_X(entry);
    bool perm_w = GET_PTE_W(entry);
    bool perm_r = GET_PTE_R(entry);
    bool perm_u = GET_PTE_U(entry);
    bool user_idx = mmu_idx == MMU_USER_IDX;

    if (mmu_idx == MMU_KERNEL_IDX) {
        *prot = PAGE_VALID | PAGE_READ | PAGE_WRITE | PAGE_EXEC;
        return;
    }

    *prot = PAGE_VALID;
    switch (access_type) {
    case MMU_INST_FETCH:
        if (user_idx && !perm_u) {
            *excp = HEX_EVENT_PRECISE;
            *cause_code = HEX_CAUSE_FETCH_NO_UPAGE;
        } else if (!perm_x) {
            *excp = HEX_EVENT_PRECISE;
            *cause_code = HEX_CAUSE_FETCH_NO_XPAGE;
        }
        break;
    case MMU_DATA_LOAD:
        if (user_idx && !perm_u) {
            *excp = HEX_EVENT_PRECISE;
            *cause_code = HEX_CAUSE_PRIV_NO_UREAD;
        } else if (!perm_r) {
            *excp = HEX_EVENT_PRECISE;
            *cause_code = HEX_CAUSE_PRIV_NO_READ;
        }
        break;
    case MMU_DATA_STORE:
        if (user_idx && !perm_u) {
            *excp = HEX_EVENT_PRECISE;
            *cause_code = HEX_CAUSE_PRIV_NO_UWRITE;
        } else if (!perm_w) {
            *excp = HEX_EVENT_PRECISE;
            *cause_code = HEX_CAUSE_PRIV_NO_WRITE;
        }
        break;
    }

    if (!user_idx || perm_u) {
        if (perm_x) {
            *prot |= PAGE_EXEC;
        }
        if (perm_r) {
            *prot |= PAGE_READ;
        }
        if (perm_w) {
            *prot |= PAGE_WRITE;
        }
    }
}

static inline bool hex_tlb_entry_match(uint64_t entry, uint8_t asid,
                                       uint32_t VA,
                                       MMUAccessType access_type, hwaddr *PA,
                                       int *prot, uint64_t *size,
                                       int32_t *excp, int *cause_code,
                                       int mmu_idx)
{
    if (hex_tlb_entry_match_noperm(entry, asid, VA, false)) {
        hex_tlb_entry_get_perm(entry, access_type, mmu_idx, prot, excp,
                               cause_code);
        *PA = hex_tlb_phys_addr(entry);
        *size = hex_tlb_page_size_bytes(entry);
        return true;
    }
    return false;
}

static bool hex_tlb_is_match(uint64_t entry1, uint64_t entry2,
                             bool consider_gbit)
{
    bool valid1 = GET_PTE_V(entry1);
    bool valid2 = GET_PTE_V(entry2);
    uint64_t size1 = hex_tlb_page_size_bytes(entry1);
    uint64_t vaddr1 = ROUND_DOWN(hex_tlb_virt_addr(entry1), size1);
    uint64_t size2 = hex_tlb_page_size_bytes(entry2);
    uint64_t vaddr2 = ROUND_DOWN(hex_tlb_virt_addr(entry2), size2);
    int asid1 = GET_PTE_ASID(entry1);
    int asid2 = GET_PTE_ASID(entry2);
    bool gbit1 = GET_PTE_G(entry1);
    bool gbit2 = GET_PTE_G(entry2);

    if (!valid1 || !valid2) {
        return false;
    }

    /* Legacy and HSV39 entries live in different sets and never overlap */
    if (GET_PTE_HSV39(entry1) != GET_PTE_HSV39(entry2)) {
        return false;
    }

    if (((vaddr1 <= vaddr2) && (vaddr2 < (vaddr1 + size1))) ||
        ((vaddr2 <= vaddr1) && (vaddr1 < (vaddr2 + size2)))) {
        if (asid1 == asid2) {
            return true;
        }
        if ((consider_gbit && gbit1) || gbit2) {
            return true;
        }
    }
    return false;
}

/* Public API */

/* Reduce an index to [0, size) for a table that is not a power of two */
static uint32_t hex_tlb_wrap(uint32_t index, uint32_t size)
{
    index &= pow2ceil(size) - 1;
    return index >= size ? index - size : index;
}

uint32_t hexagon_tlb_wrap_index(HexagonTLBState *tlb, uint32_t index)
{
    if (tlb->dma_entries && (index & HEX_DMA_TLB_OFFSET)) {
        return HEX_DMA_TLB_OFFSET +
               hex_tlb_wrap(index - HEX_DMA_TLB_OFFSET, tlb->dma_entries);
    }
    return hex_tlb_wrap(index, tlb->num_entries);
}

/* The entry at an index returned by hexagon_tlb_wrap_index() */
static uint64_t *hex_tlb_slot(HexagonTLBState *tlb, uint32_t index)
{
    if (index >= HEX_DMA_TLB_OFFSET) {
        g_assert(index - HEX_DMA_TLB_OFFSET < tlb->dma_entries);
        return &tlb->dma_tlb[index - HEX_DMA_TLB_OFFSET];
    }
    g_assert(index < tlb->num_entries);
    return &tlb->entries[index];
}

bool hexagon_tlb_decode_entry(uint64_t raw_entry, HexagonTLBMapping *mapping)
{
    /* Only the legacy entries are mapped */
    uint64_t entry = hex_tlb_as_kind(raw_entry, false);
    uint64_t size;

    if (!GET_PTE_V(entry)) {
        return false;
    }

    size = hex_tlb_page_size_bytes(entry);
    mapping->size = size;
    mapping->va = ROUND_DOWN(hex_tlb_virt_addr(entry), size);
    mapping->pa = hex_tlb_phys_addr(entry);
    mapping->global = GET_PTE_G(entry);
    mapping->asid = GET_PTE_ASID(entry);
    return true;
}

uint64_t hexagon_tlb_read(HexagonTLBState *tlb, uint32_t index)
{
    QEMU_LOCK_GUARD(&tlb->lock);
    return *hex_tlb_slot(tlb, index);
}

uint64_t hexagon_tlb_write(HexagonTLBState *tlb, uint32_t index,
                           uint64_t value)
{
    uint64_t *slot;
    uint64_t old;

    QEMU_LOCK_GUARD(&tlb->lock);
    slot = hex_tlb_slot(tlb, index);
    old = *slot;
    *slot = value;
    return old;
}

uint32_t hexagon_tlb_invalidate_asid(HexagonTLBState *tlb, uint32_t asid)
{
    uint32_t invalidated = 0;

    QEMU_LOCK_GUARD(&tlb->lock);
    for (uint32_t i = 0; i < tlb->num_entries; i++) {
        uint64_t entry = tlb->entries[i];

        if (!GET_PTE_V(entry) || GET_PTE_G(entry) ||
            GET_PTE_ASID(entry) != asid) {
            continue;
        }
        tlb->entries[i] = deposit64(entry, 63, 1, 0);
        invalidated++;
    }
    for (uint32_t i = 0; i < tlb->dma_entries; i++) {
        uint64_t entry = tlb->dma_tlb[i];

        if (!GET_PTE_V(entry) || GET_PTE_G(entry) ||
            GET_PTE_ASID(entry) != asid) {
            continue;
        }
        tlb->dma_tlb[i] = deposit64(entry, 63, 1, 0);
    }

    return invalidated;
}

bool hexagon_tlb_find_match(HexagonTLBState *tlb, uint32_t asid,
                            uint32_t VA, MMUAccessType access_type,
                            hwaddr *PA, int *prot, uint64_t *size,
                            int32_t *excp, int *cause_code, int mmu_idx)
{
    *PA = 0;
    *prot = 0;
    *size = 0;
    *excp = 0;
    *cause_code = 0;

    QEMU_LOCK_GUARD(&tlb->lock);
    for (uint32_t i = 0; i < tlb->num_entries; i++) {
        if (hex_tlb_entry_match(hex_tlb_as_kind(tlb->entries[i], false), asid,
                                VA, access_type, PA, prot, size, excp,
                                cause_code, mmu_idx)) {
            if (*excp == 0) {
                for (i++; i < tlb->num_entries; i++) {
                    if (hex_tlb_entry_match_noperm(
                            hex_tlb_as_kind(tlb->entries[i], false), asid,
                            VA, false)) {
                        *excp = HEX_EVENT_IMPRECISE;
                        *cause_code = HEX_CAUSE_IMPRECISE_MULTI_TLB_MATCH;
                        break;
                    }
                }
            }
            return true;
        }
    }
    return false;
}

uint32_t hexagon_tlb_lookup(HexagonTLBState *tlb, uint32_t asid,
                            uint32_t VA, uint32_t *imprecise_exception,
                            int *cause_code)
{
    uint32_t not_found = 0x80000000;
    uint32_t idx = not_found;

    QEMU_LOCK_GUARD(&tlb->lock);
    *imprecise_exception = 0;
    for (uint32_t i = 0; i < tlb->num_entries; i++) {
        uint64_t entry = hex_tlb_as_kind(tlb->entries[i], false);
        if (hex_tlb_entry_match_noperm(entry, asid, VA, false)) {
            if (idx != not_found) {
                *imprecise_exception = HEX_EVENT_IMPRECISE;
                *cause_code = HEX_CAUSE_IMPRECISE_MULTI_TLB_MATCH;
                break;
            }
            idx = i;
        }
    }

    if (idx == not_found) {
        qemu_log_mask(CPU_LOG_MMU,
                      "%s: 0x%" PRIx32 ", 0x%08" PRIx32 " => NOT FOUND\n",
                      __func__, asid, VA);
    } else {
        qemu_log_mask(CPU_LOG_MMU,
                      "%s: 0x%" PRIx32 ", 0x%08" PRIx32 " => %d\n",
                      __func__, asid, VA, idx);
    }

    return idx;
}

uint32_t hexagon_tlb_lookup_extended(HexagonTLBState *tlb, uint32_t asid,
                                     uint64_t VA,
                                     uint32_t *imprecise_exception,
                                     int *cause_code)
{
    uint32_t not_found = 0x80000000;
    uint32_t idx = not_found;

    QEMU_LOCK_GUARD(&tlb->lock);
    *imprecise_exception = 0;
    for (uint32_t i = 0; i < tlb->dma_entries; i++) {
        if (hex_tlb_entry_match_noperm(hex_tlb_as_kind(tlb->dma_tlb[i], true),
                                       asid, VA, true)) {
            if (idx != not_found) {
                *imprecise_exception = HEX_EVENT_IMPRECISE;
                *cause_code = HEX_CAUSE_IMPRECISE_MULTI_TLB_MATCH;
                break;
            }
            idx = HEX_DMA_TLB_OFFSET + i;
        }
    }

    if (idx == not_found) {
        qemu_log_mask(CPU_LOG_MMU,
                      "%s: 0x%" PRIx32 ", 0x%016" PRIx64 " => NOT FOUND\n",
                      __func__, asid, VA);
    } else {
        qemu_log_mask(CPU_LOG_MMU,
                      "%s: 0x%" PRIx32 ", 0x%016" PRIx64 " => %d\n",
                      __func__, asid, VA, idx);
    }

    return idx;
}

/*
 * Return codes:
 * 0 or positive             index of match
 * -1                        multiple matches
 * -2                        no match
 *
 * An HSV39 entry is checked against the HSV39 entries, a legacy entry against
 * the legacy ones.
 */
int hexagon_tlb_check_overlap(HexagonTLBState *tlb, uint64_t entry,
                              uint64_t index)
{
    bool extended = GET_PTE_HSV39(entry);
    uint32_t count = extended ? tlb->dma_entries : tlb->num_entries;
    uint32_t base = extended ? HEX_DMA_TLB_OFFSET : 0;
    uint64_t *entries = extended ? tlb->dma_tlb : tlb->entries;
    int matches = 0;
    int last_match = 0;

    QEMU_LOCK_GUARD(&tlb->lock);
    for (uint32_t i = 0; i < count; i++) {
        if (hex_tlb_is_match(entry, hex_tlb_as_kind(entries[i], extended),
                             false)) {
            matches++;
            last_match = base + i;
        }
    }

    if (matches == 1) {
        return last_match;
    }
    if (matches == 0) {
        return -2;
    }
    return -1;
}

uint32_t hexagon_tlb_get_num_entries(HexagonTLBState *tlb)
{
    return tlb->num_entries;
}

uint32_t hexagon_tlb_get_dma_entries(HexagonTLBState *tlb)
{
    return tlb->dma_entries;
}

/* QOM lifecycle */

static void hexagon_tlb_init(Object *obj)
{
    HexagonTLBState *s = HEXAGON_TLB(obj);

    qemu_mutex_init(&s->lock);
}

static void hexagon_tlb_finalize(Object *obj)
{
    HexagonTLBState *s = HEXAGON_TLB(obj);

    qemu_mutex_destroy(&s->lock);
}

static void hexagon_tlb_realize(DeviceState *dev, Error **errp)
{
    HexagonTLBState *s = HEXAGON_TLB(dev);

    if (s->num_entries == 0 || s->num_entries > MAX_TLB_ENTRIES) {
        error_setg(errp, "Invalid TLB num-entries: %" PRIu32,
                   s->num_entries);
        return;
    }
    if (s->dma_entries && s->num_entries > HEX_DMA_TLB_OFFSET) {
        error_setg(errp, "num-entries must not exceed %d when "
                   "dma-entries is set", HEX_DMA_TLB_OFFSET);
        return;
    }
    s->entries = g_new0(uint64_t, s->num_entries);
    s->dma_tlb = g_new0(uint64_t, s->dma_entries);
}

static void hexagon_tlb_unrealize(DeviceState *dev)
{
    HexagonTLBState *s = HEXAGON_TLB(dev);
    g_free(s->entries);
    s->entries = NULL;
    g_free(s->dma_tlb);
    s->dma_tlb = NULL;
}

static void hexagon_tlb_reset_hold(Object *obj, ResetType type)
{
    HexagonTLBState *s = HEXAGON_TLB(obj);

    QEMU_LOCK_GUARD(&s->lock);
    if (s->entries) {
        memset(s->entries, 0, sizeof(uint64_t) * s->num_entries);
    }
    if (s->dma_tlb) {
        memset(s->dma_tlb, 0, sizeof(uint64_t) * s->dma_entries);
    }
}

static bool hexagon_tlb_dma_needed(void *opaque)
{
    HexagonTLBState *s = opaque;

    return s->dma_entries != 0;
}

static const VMStateDescription vmstate_hexagon_tlb_dma = {
    .name = "hexagon-tlb/dma",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = hexagon_tlb_dma_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(dma_entries, HexagonTLBState),
        VMSTATE_VARRAY_UINT32_ALLOC(dma_tlb, HexagonTLBState, dma_entries,
                                    0, vmstate_info_uint64, uint64_t),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_hexagon_tlb = {
    .name = "hexagon-tlb",
    .version_id = 0,
    .minimum_version_id = 0,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(num_entries, HexagonTLBState),
        VMSTATE_VARRAY_UINT32_ALLOC(entries, HexagonTLBState, num_entries,
                                    0, vmstate_info_uint64, uint64_t),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_hexagon_tlb_dma,
        NULL
    },
};

static const Property hexagon_tlb_properties[] = {
    DEFINE_PROP_UINT32("num-entries", HexagonTLBState, num_entries,
                       MAX_TLB_ENTRIES),
    /* The number of HSV39 entries, which the core indexes from 512 */
    DEFINE_PROP_UINT32("dma-entries", HexagonTLBState, dma_entries, 0),
};

static void hexagon_tlb_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->realize = hexagon_tlb_realize;
    dc->unrealize = hexagon_tlb_unrealize;
    rc->phases.hold = hexagon_tlb_reset_hold;
    dc->vmsd = &vmstate_hexagon_tlb;
    dc->user_creatable = false;
    device_class_set_props(dc, hexagon_tlb_properties);
}

static const TypeInfo hexagon_tlb_info = {
    .name = TYPE_HEXAGON_TLB,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HexagonTLBState),
    .instance_init = hexagon_tlb_init,
    .instance_finalize = hexagon_tlb_finalize,
    .class_init = hexagon_tlb_class_init,
};

static void hexagon_tlb_register_types(void)
{
    type_register_static(&hexagon_tlb_info);
}

type_init(hexagon_tlb_register_types)
