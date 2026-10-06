/*
 * Hexagon User-DMA Engine
 *
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

/*
 * This models the "User DMA" chapter of the Hexagon system-level
 * specification: the 16-byte linear and 32-byte Type 0 2D box-copy
 * descriptors, the version-2 Type 3 L2Fetch, Type 4 gather and Type 8
 * destination constant-fill descriptors, and the version-4 Type 9 wide 2D
 * descriptor, plus the dmstart/dmlink/dmpoll/dmwait/dmpause/dmresume
 * instructions.  Monitor-mode config-space access implements DM2, DM4, DM5
 * and DM8-DM12.  The monitor-mode synchronization commands are not
 * implemented.
 *
 * The engine is synchronous: a chain runs to completion inside the
 * instruction that starts it, so dmpoll/dmwait never observe a running
 * engine.  To keep a malformed chain from wedging QEMU, one chain is limited
 * to DMA_MAX_CHAIN_DESCRIPTORS descriptors and DMA_MAX_CHAIN_WORK units of
 * work (one per byte or row); larger chains end in the error state.
 *
 * Guest memory faults raised while accessing a descriptor or its payload are
 * delivered to the guest as ordinary exceptions.  They are not captured in
 * DM4/DM5, which only record the errors the engine itself detects.  In
 * linux-user mode such a fault is terminal and leaves DM0 in the error state.
 * In system mode it is a TLB miss or permission fault that the guest handles
 * and returns from, and the instruction that started the engine is replayed.
 * The DMA simply waits for the fault to be fixed, so DM0 is left as it was.
 */

#include "qemu/osdep.h"
#include "cpu.h"
#include "dma.h"
#include "accel/tcg/cpu-ldst.h"
#include "accel/tcg/probe.h"
#include "qemu/log.h"
#include "trace.h"
#ifndef CONFIG_USER_ONLY
#include "hw/hexagon/hexagon_globalreg.h"
#include "system/memory.h"
#endif

/* Error syndrome codes: the subset of DM4's encoding this model produces. */
enum {
    DMA_SYNDROME_INVALID_ALIGNMENT = 1,
    DMA_SYNDROME_INVALID_TYPE = 2,
    DMA_SYNDROME_UNSUPPORTED = 3,
    DMA_SYNDROME_CHAIN_LIMIT = 4,
    DMA_SYNDROME_MEMORY_ACCESS = 5,
};

#define DMA_MAX_CHAIN_DESCRIPTORS   1024
#define DMA_MAX_CHAIN_WORK          (UINT64_C(64) << 20)

/*
 * Descriptor byte layout.  Guest memory is never aliased through a host
 * struct: every field is read/written with the normal cpu_ld/st*_data_ra()
 * accessors at these offsets, so ordinary guest MMU/fault behavior applies
 * to descriptor and payload access alike.
 */
#define DESC_OFF_NEXT               0
#define DESC_OFF_CTRL               4
#define DESC_OFF_SRC                8
#define DESC_OFF_DST                12
#define DESC_TYPE0_SIZE             16

#define DESC_OFF_TYPE               16   /* low byte: DescriptorType */
#define DESC_OFF_ROI                20   /* roiheight:roiwidth */
#define DESC_OFF_STRIDE             24   /* dststride:srcstride */
#define DESC_OFF_WIDTHOFFSET        28   /* dstwidthoffset:srcwidthoffset */
#define DESC_TYPE1_SIZE             32

#define DESC_ALIGNMENT              16

/* CTRL word (offset DESC_OFF_CTRL) */
#define DESC_DSTATE_MASK            0x80000000
#define DESC_BYPASSSRC_MASK         0x20000000
#define DESC_BYPASSDST_MASK         0x10000000
#define DESC_SRCCOMP_MASK           0x08000000
#define DESC_DSTCOMP_MASK           0x04000000
/*
 * This is the descriptor's "DescriptorSize" field (16-byte vs 32-byte
 * layout), not its "DescriptorType" byte (DESC_OFF_TYPE).  A 32-byte
 * descriptor still needs its DescriptorType byte checked to know which
 * of the many 32-byte descriptor shapes it actually is.
 */
#define DESC_DESCTYPE_MASK          0x03000000
#define DESC_DESCTYPE_SHIFT         24
#define DESC_DESCTYPE_TYPE0         0
#define DESC_DESCTYPE_TYPE1         1
#define DESC_LENGTH_MASK            0x00FFFFFF
/*
 * The Order and Bypass bits are legal and commonly set.  Order is a no-op
 * because the engine is synchronous, so every earlier descriptor in the
 * chain is already complete.  Bypass is a no-op because this model has no
 * separate cached/bypass memory path.  Compression (SrcComp/DstComp) is the
 * only control pair that is not implemented.
 */
#define DESC_UNSUPPORTED_CTRL_MASK  (DESC_SRCCOMP_MASK | DESC_DSTCOMP_MASK)

/* DescriptorType byte (offset DESC_OFF_TYPE), 32-byte descriptors only. */
#define DESC_TYPE_FIELD_MASK        0x000000FF
#define DESC_TYPE_FILL_SHIFT        8
enum {
    DESC_TYPE_2D = 0,
    DESC_TYPE_L2FETCH = 3,
    DESC_TYPE_GATHER = 4,
    DESC_TYPE_CONSTANT_FILL = 8,
    DESC_TYPE_WIDE_2D = 9,
};

/* ROI word (offset DESC_OFF_ROI), type1 only */
#define DESC_ROIWIDTH_MASK          0x0000FFFF
#define DESC_ROIHEIGHT_MASK         0xFFFF0000
#define DESC_ROIHEIGHT_SHIFT        16

/* Stride word (offset DESC_OFF_STRIDE), type1 only */
#define DESC_SRCSTRIDE_MASK         0x0000FFFF
#define DESC_DSTSTRIDE_MASK         0xFFFF0000
#define DESC_DSTSTRIDE_SHIFT        16

/* Type 9 (wide 2D) packs its ROI and stride words differently. */
#define DESC_WIDE_WIDTH_MASK        0x00FFFFFF
#define DESC_WIDE_HEIGHT_LO_SHIFT   24
#define DESC_WIDE_HEIGHT_HI_MASK    0x000000FF
#define DESC_WIDE_HEIGHT_HI_SHIFT   8
#define DESC_WIDE_SRCSTRIDE_SHIFT   8

/* Constraints of the Type 4 (gather) descriptor. */
#define GATHER_LIST_ENTRY_SIZE      sizeof(uint32_t)
#define GATHER_DST_ALIGNMENT        128
#define GATHER_SRC_ALIGNMENT        32

typedef struct HexagonDMAMemory {
    CPUHexagonState *env;
    int mmu_idx;
    uintptr_t ra;
#ifndef CONFIG_USER_ONLY
    /* The address space the engine's bus accesses are made in. */
    AddressSpace *as;
#endif
} HexagonDMAMemory;

typedef enum DMAKind {
    DMA_COPY,
    DMA_FILL,
    DMA_GATHER,
    DMA_L2FETCH,
} DMAKind;

/* A decoded 2D transfer: height rows of width bytes. */
typedef struct DMATransfer {
    DMAKind kind;
    target_ulong src;
    target_ulong dst;
    uint32_t width;
    uint32_t height;
    uint32_t srcstride;
    uint32_t dststride;
    uint8_t fill_value;
} DMATransfer;

void hexagon_dma_reset(HexagonDMAState *dma)
{
    dma->status = DM0_STATUS_IDLE;
    dma->syndrome = 0;
    dma->desc_ptr = 0;
}

uint32_t hexagon_dma_htid(HexagonCPU *cpu)
{
#ifdef CONFIG_USER_ONLY
    return 0;
#else
    return cpu->env.threadId;
#endif
}

uint32_t hexagon_dma_version(HexagonCPU *cpu)
{
    return cpu->dma_version;
}

#ifdef CONFIG_USER_ONLY
uint32_t hexagon_dma_model_version(HexagonCPU *cpu)
{
    HexagonVersion cpu_version = cpu->cfg.hex_def->hex_version;

    if (cpu_version >= HEX_VER_V81) {
        return 8;
    } else if (cpu_version >= HEX_VER_V79) {
        return 6;
    } else if (cpu_version >= HEX_VER_V75) {
        return 4;
    } else if (cpu_version >= HEX_VER_V73) {
        return 2;
    } else if (cpu_version >= HEX_VER_V68) {
        return 1;
    }
    return 0;
}
#endif

static uint32_t dma_page_offset(target_ulong addr)
{
    return addr & ((1u << TARGET_PAGE_BITS) - 1);
}

static uint32_t dma_page_left(target_ulong addr)
{
    return (1u << TARGET_PAGE_BITS) - dma_page_offset(addr);
}

#ifdef CONFIG_USER_ONLY

static uint32_t dma_ldl(const HexagonDMAMemory *mem, target_ulong addr)
{
    return cpu_ldl_le_data_ra(mem->env, addr, mem->ra);
}

static void dma_stl(const HexagonDMAMemory *mem, target_ulong addr,
                    uint32_t value)
{
    cpu_stl_le_data_ra(mem->env, addr, value, mem->ra);
}

/* Copy length bytes from src to dst, a page at a time. */
static void dma_copy(const HexagonDMAMemory *mem, target_ulong dst,
                     target_ulong src, uint32_t length)
{
    while (length != 0) {
        uint32_t chunk = MIN(length, MIN(dma_page_left(src),
                                         dma_page_left(dst)));
        void *src_host = probe_read(mem->env, src, chunk, mem->mmu_idx,
                                    mem->ra);
        void *dst_host = probe_write(mem->env, dst, chunk, mem->mmu_idx,
                                     mem->ra);

        if (src_host && dst_host) {
            memmove(dst_host, src_host, chunk);
        } else {
            for (uint32_t i = 0; i < chunk; i++) {
                uint8_t byte = cpu_ldub_data_ra(mem->env, src + i, mem->ra);
                cpu_stb_data_ra(mem->env, dst + i, byte, mem->ra);
            }
        }
        src += chunk;
        dst += chunk;
        length -= chunk;
    }
}

static void dma_fill(const HexagonDMAMemory *mem, target_ulong dst,
                     uint32_t length, uint8_t value)
{
    while (length != 0) {
        uint32_t chunk = MIN(length, dma_page_left(dst));
        void *dst_host = probe_write(mem->env, dst, chunk, mem->mmu_idx,
                                     mem->ra);

        if (dst_host) {
            memset(dst_host, value, chunk);
        } else {
            for (uint32_t i = 0; i < chunk; i++) {
                cpu_stb_data_ra(mem->env, dst + i, value, mem->ra);
            }
        }
        dst += chunk;
        length -= chunk;
    }
}

#else /* !CONFIG_USER_ONLY */

/*
 * System emulation translates every virtual address with the core's MMU, so
 * the engine takes the same TLB misses and protection faults as a load or
 * store would, and then makes the access to the resulting physical address
 * in the engine's own address space.
 */
static hwaddr dma_translate(const HexagonDMAMemory *mem, target_ulong addr,
                            uint32_t length, MMUAccessType access_type,
                            MemTxAttrs *attrs)
{
    CPUTLBEntryFull *full;
    void *host;

    probe_access_full(mem->env, addr, length, access_type, mem->mmu_idx,
                      false, &host, &full, mem->ra);
    *attrs = full->attrs;
    return full->phys_addr | dma_page_offset(addr);
}

static void dma_check_result(MemTxResult res, hwaddr paddr, bool is_write)
{
    if (res != MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "hexagon: user DMA bus error on %s of 0x%" HWADDR_PRIx
                      "\n", is_write ? "write" : "read", paddr);
    }
}

/* Read length bytes at addr, a page at a time. */
static void dma_read(const HexagonDMAMemory *mem, target_ulong addr,
                     void *buf, uint32_t length)
{
    uint8_t *dst = buf;

    while (length != 0) {
        uint32_t chunk = MIN(length, dma_page_left(addr));
        MemTxAttrs attrs;
        hwaddr paddr = dma_translate(mem, addr, chunk, MMU_DATA_LOAD, &attrs);

        dma_check_result(address_space_read(mem->as, paddr, attrs, dst, chunk),
                         paddr, false);
        addr += chunk;
        dst += chunk;
        length -= chunk;
    }
}

/* Write length bytes at addr, a page at a time. */
static void dma_write(const HexagonDMAMemory *mem, target_ulong addr,
                      const void *buf, uint32_t length)
{
    const uint8_t *src = buf;

    while (length != 0) {
        uint32_t chunk = MIN(length, dma_page_left(addr));
        MemTxAttrs attrs;
        hwaddr paddr = dma_translate(mem, addr, chunk, MMU_DATA_STORE, &attrs);

        dma_check_result(address_space_write(mem->as, paddr, attrs, src,
                                             chunk), paddr, true);
        addr += chunk;
        src += chunk;
        length -= chunk;
    }
}

static uint32_t dma_ldl(const HexagonDMAMemory *mem, target_ulong addr)
{
    uint8_t buf[sizeof(uint32_t)] = { };

    dma_read(mem, addr, buf, sizeof(buf));
    return ldl_le_p(buf);
}

static void dma_stl(const HexagonDMAMemory *mem, target_ulong addr,
                    uint32_t value)
{
    uint8_t buf[sizeof(uint32_t)];

    stl_le_p(buf, value);
    dma_write(mem, addr, buf, sizeof(buf));
}

/* Copy length bytes from src to dst, a page at a time. */
static void dma_copy(const HexagonDMAMemory *mem, target_ulong dst,
                     target_ulong src, uint32_t length)
{
    uint8_t buf[1u << TARGET_PAGE_BITS];

    while (length != 0) {
        uint32_t chunk = MIN(length, MIN(dma_page_left(src),
                                         dma_page_left(dst)));

        memset(buf, 0, chunk);
        dma_read(mem, src, buf, chunk);
        dma_write(mem, dst, buf, chunk);
        src += chunk;
        dst += chunk;
        length -= chunk;
    }
}

static void dma_fill(const HexagonDMAMemory *mem, target_ulong dst,
                     uint32_t length, uint8_t value)
{
    uint8_t buf[1u << TARGET_PAGE_BITS];

    memset(buf, value, MIN(length, sizeof(buf)));
    while (length != 0) {
        uint32_t chunk = MIN(length, dma_page_left(dst));

        dma_write(mem, dst, buf, chunk);
        dst += chunk;
        length -= chunk;
    }
}

#endif /* CONFIG_USER_ONLY */

/* Raise the guest fault, if any, for accessing [addr, addr + length). */
static void dma_probe_range(const HexagonDMAMemory *mem, target_ulong addr,
                            uint32_t length, MMUAccessType access_type)
{
    while (length != 0) {
        uint32_t chunk = MIN(length, dma_page_left(addr));

        probe_access(mem->env, addr, chunk, access_type, mem->mmu_idx,
                     mem->ra);
        addr += chunk;
        length -= chunk;
    }
}

/* Does [addr, addr + length) wrap around the end of the address space? */
static bool dma_range_wraps(uint64_t addr, uint64_t length)
{
    return length != 0 && addr + length - 1 > UINT32_MAX;
}

/* Do rows rows of width bytes, stride apart, stay inside the address space? */
static bool dma_span_ok(target_ulong base, uint32_t rows, uint32_t stride,
                        uint32_t width)
{
    if (rows == 0 || width == 0) {
        return true;
    }
    return !dma_range_wraps(base, (uint64_t)(rows - 1) * stride + width);
}

/*
 * In linux-user mode a guest memory fault ends the program or runs a signal
 * handler and never returns to the faulting instruction, so leave a terminal
 * state behind in case a fault unwinds out of the engine before the next
 * descriptor step completes.  This is local to the engine: the shared DM4/DM5
 * registers record only detected errors.
 *
 * In system mode the fault is replayable, and the replayed DMStart, DMResume
 * or DMLink only acts on an engine that is not in the error state, so
 * nothing is staged.
 */
static void dma_stage_fault(HexagonDMAState *dma, target_ulong desc_va)
{
#ifdef CONFIG_USER_ONLY
    dma->status = DM0_STATUS_ERROR;
    dma->syndrome = DMA_SYNDROME_MEMORY_ACCESS;
    dma->desc_ptr = desc_va;
#endif
}

static void dma_set_error(HexagonCPU *cpu, target_ulong desc_va,
                          uint32_t syndrome)
{
    HexagonDMAState *dma = &cpu->dma;
    uint32_t htid = hexagon_dma_htid(cpu);

    dma->status = DM0_STATUS_ERROR;
    dma->syndrome = syndrome;
    dma->desc_ptr = desc_va;
#ifndef CONFIG_USER_ONLY
    if (cpu->globalregs) {
        hexagon_dma_capture_error(cpu->globalregs, htid, syndrome, desc_va);
    }
#endif
    trace_hexagon_dma_error(htid, desc_va, syndrome);
}

/* Fetch a zero-means-64K stride field (DMA version 2 and later). */
static uint32_t dma_stride16(uint32_t field, bool zero_is_max)
{
    return (field == 0 && zero_is_max) ? UINT16_MAX + 1 : field;
}

/* Type 0 2D box copy: a roiheight x roiwidth block. */
static uint32_t dma_decode_2d(HexagonCPU *cpu, const HexagonDMAMemory *mem,
                              target_ulong desc_va, DMATransfer *xfer)
{
    uint32_t roi = dma_ldl(mem, desc_va + DESC_OFF_ROI);
    uint32_t stride = dma_ldl(mem, desc_va + DESC_OFF_STRIDE);
    bool v2 = hexagon_dma_version(cpu) >= 2;

    xfer->kind = DMA_COPY;
    xfer->src = dma_ldl(mem, desc_va + DESC_OFF_SRC);
    xfer->width = roi & DESC_ROIWIDTH_MASK;
    xfer->height = (roi & DESC_ROIHEIGHT_MASK) >> DESC_ROIHEIGHT_SHIFT;
    xfer->srcstride = dma_stride16(stride & DESC_SRCSTRIDE_MASK, v2);
    xfer->dststride = dma_stride16((stride & DESC_DSTSTRIDE_MASK) >>
                                   DESC_DSTSTRIDE_SHIFT, v2);
    return 0;
}

/* Type 8: fill the destination box with a constant byte. */
static uint32_t dma_decode_fill(HexagonCPU *cpu, const HexagonDMAMemory *mem,
                                target_ulong desc_va, DMATransfer *xfer)
{
    uint32_t roi = dma_ldl(mem, desc_va + DESC_OFF_ROI);
    uint32_t stride = dma_ldl(mem, desc_va + DESC_OFF_STRIDE);

    if (hexagon_dma_version(cpu) < 2 ||
        (stride & DESC_SRCSTRIDE_MASK) != 0) {
        return DMA_SYNDROME_UNSUPPORTED;
    }
    xfer->kind = DMA_FILL;
    xfer->width = roi & DESC_ROIWIDTH_MASK;
    xfer->height = (roi & DESC_ROIHEIGHT_MASK) >> DESC_ROIHEIGHT_SHIFT;
    xfer->dststride = dma_stride16((stride & DESC_DSTSTRIDE_MASK) >>
                                   DESC_DSTSTRIDE_SHIFT, true);
    xfer->fill_value = dma_ldl(mem, desc_va + DESC_OFF_TYPE) >>
                       DESC_TYPE_FILL_SHIFT;
    return 0;
}

/* Type 4: copy rows named by a list of source addresses. */
static uint32_t dma_decode_gather(HexagonCPU *cpu, const HexagonDMAMemory *mem,
                                  target_ulong desc_va, DMATransfer *xfer)
{
    uint32_t roi = dma_ldl(mem, desc_va + DESC_OFF_ROI);
    uint32_t stride = dma_ldl(mem, desc_va + DESC_OFF_STRIDE);

    xfer->kind = DMA_GATHER;
    xfer->src = dma_ldl(mem, desc_va + DESC_OFF_SRC);
    xfer->dst = dma_ldl(mem, desc_va + DESC_OFF_DST);
    xfer->width = roi & DESC_ROIWIDTH_MASK;
    xfer->height = (roi & DESC_ROIHEIGHT_MASK) >> DESC_ROIHEIGHT_SHIFT;
    xfer->srcstride = stride & DESC_SRCSTRIDE_MASK;
    xfer->dststride = (stride & DESC_DSTSTRIDE_MASK) >> DESC_DSTSTRIDE_SHIFT;

    if (hexagon_dma_version(cpu) < 2 ||
        xfer->src % GATHER_LIST_ENTRY_SIZE != 0 ||
        xfer->dst % GATHER_DST_ALIGNMENT != 0 ||
        xfer->srcstride != GATHER_LIST_ENTRY_SIZE ||
        xfer->dststride != GATHER_DST_ALIGNMENT ||
        (xfer->width != 32 && xfer->width != 64 && xfer->width != 96 &&
         xfer->width != 128)) {
        return DMA_SYNDROME_UNSUPPORTED;
    }
    return 0;
}

/* Type 3: prefetch rows into the L2 cache; there is no destination. */
static uint32_t dma_decode_l2fetch(HexagonCPU *cpu, const HexagonDMAMemory *mem,
                                   target_ulong desc_va, uint32_t ctrl,
                                   DMATransfer *xfer)
{
    uint32_t roi = dma_ldl(mem, desc_va + DESC_OFF_ROI);
    uint32_t stride = dma_ldl(mem, desc_va + DESC_OFF_STRIDE);

    if (hexagon_dma_version(cpu) < 2 ||
        (ctrl & (DESC_BYPASSSRC_MASK | DESC_BYPASSDST_MASK)) ||
        (stride & DESC_DSTSTRIDE_MASK) != 0) {
        return DMA_SYNDROME_UNSUPPORTED;
    }
    xfer->kind = DMA_L2FETCH;
    xfer->src = dma_ldl(mem, desc_va + DESC_OFF_SRC);
    xfer->width = roi & DESC_ROIWIDTH_MASK;
    xfer->height = (roi & DESC_ROIHEIGHT_MASK) >> DESC_ROIHEIGHT_SHIFT;
    xfer->srcstride = dma_stride16(stride & DESC_SRCSTRIDE_MASK, true);
    return 0;
}

/* Type 9: 2D copy with 24-bit width, 16-bit height and 24-bit strides. */
static uint32_t dma_decode_wide_2d(HexagonCPU *cpu, const HexagonDMAMemory *mem,
                                   target_ulong desc_va, uint32_t ctrl,
                                   DMATransfer *xfer)
{
    uint32_t roi = dma_ldl(mem, desc_va + DESC_OFF_ROI);
    uint32_t stride = dma_ldl(mem, desc_va + DESC_OFF_STRIDE);

    if (hexagon_dma_version(cpu) < 4) {
        return DMA_SYNDROME_UNSUPPORTED;
    }
    xfer->kind = DMA_COPY;
    xfer->src = dma_ldl(mem, desc_va + DESC_OFF_SRC);
    xfer->width = roi & DESC_WIDE_WIDTH_MASK;
    xfer->height = (roi >> DESC_WIDE_HEIGHT_LO_SHIFT) |
                   ((stride & DESC_WIDE_HEIGHT_HI_MASK) <<
                    DESC_WIDE_HEIGHT_HI_SHIFT);
    xfer->srcstride = stride >> DESC_WIDE_SRCSTRIDE_SHIFT;
    xfer->dststride = ctrl & DESC_LENGTH_MASK;
    if (xfer->srcstride == 0) {
        xfer->srcstride = 1 << 24;
    }
    if (xfer->dststride == 0) {
        xfer->dststride = 1 << 24;
    }
    return 0;
}

/*
 * Decode a 32-byte descriptor into a transfer.  Returns 0, or the syndrome
 * for a descriptor the engine rejects.
 */
static uint32_t dma_decode_type1(HexagonCPU *cpu, const HexagonDMAMemory *mem,
                                 target_ulong desc_va, uint32_t ctrl,
                                 DMATransfer *xfer)
{
    uint32_t desc_type;

    if (desc_va % DESC_TYPE1_SIZE != 0) {
        return DMA_SYNDROME_INVALID_ALIGNMENT;
    }
    dma_probe_range(mem, desc_va, DESC_TYPE1_SIZE, MMU_DATA_LOAD);
    if (dma_ldl(mem, desc_va + DESC_OFF_WIDTHOFFSET) != 0) {
        return DMA_SYNDROME_UNSUPPORTED;
    }

    xfer->dst = dma_ldl(mem, desc_va + DESC_OFF_DST);
    desc_type = dma_ldl(mem, desc_va + DESC_OFF_TYPE) & DESC_TYPE_FIELD_MASK;
    switch (desc_type) {
    case DESC_TYPE_2D:
        return dma_decode_2d(cpu, mem, desc_va, xfer);
    case DESC_TYPE_CONSTANT_FILL:
        return dma_decode_fill(cpu, mem, desc_va, xfer);
    case DESC_TYPE_GATHER:
        return dma_decode_gather(cpu, mem, desc_va, xfer);
    case DESC_TYPE_L2FETCH:
        return dma_decode_l2fetch(cpu, mem, desc_va, ctrl, xfer);
    case DESC_TYPE_WIDE_2D:
        return dma_decode_wide_2d(cpu, mem, desc_va, ctrl, xfer);
    default:
        return DMA_SYNDROME_UNSUPPORTED;
    }
}

static HexagonDMAMemory dma_memory(HexagonCPU *cpu, uintptr_t ra)
{
    CPUHexagonState *env = &cpu->env;
    HexagonDMAMemory mem = {
        .env = env,
        .mmu_idx = cpu_mmu_index(env_cpu(env), false),
        .ra = ra,
#ifndef CONFIG_USER_ONLY
        .as = &cpu->dma_as,
#endif
    };

    return mem;
}

/*
 * Reject a transfer whose rows would run off the end of the address space.
 * Gather reads one list entry per row from src, so the bound applies to the
 * list rather than to the rows it names.
 */
static bool dma_xfer_in_range(const DMATransfer *xfer)
{
    switch (xfer->kind) {
    case DMA_COPY:
        return dma_span_ok(xfer->src, xfer->height, xfer->srcstride,
                           xfer->width) &&
               dma_span_ok(xfer->dst, xfer->height, xfer->dststride,
                           xfer->width);
    case DMA_FILL:
        return dma_span_ok(xfer->dst, xfer->height, xfer->dststride,
                           xfer->width);
    case DMA_GATHER:
        return dma_span_ok(xfer->src, xfer->height, GATHER_LIST_ENTRY_SIZE,
                           GATHER_LIST_ENTRY_SIZE) &&
               dma_span_ok(xfer->dst, xfer->height, xfer->dststride,
                           xfer->width);
    case DMA_L2FETCH:
        return dma_span_ok(xfer->src, xfer->height, xfer->srcstride,
                           xfer->width);
    default:
        g_assert_not_reached();
    }
}

/*
 * Every gather source row must be 32-byte aligned and stay inside the
 * address space; check before copying.
 */
static bool dma_gather_list_valid(const HexagonDMAMemory *mem,
                                  const DMATransfer *xfer)
{
    for (uint32_t row = 0; row < xfer->height; row++) {
        uint32_t entry = dma_ldl(mem, xfer->src +
                                 row * GATHER_LIST_ENTRY_SIZE);

        if (entry % GATHER_SRC_ALIGNMENT != 0 ||
            dma_range_wraps(entry, xfer->width)) {
            return false;
        }
    }
    return true;
}

static void dma_execute(const HexagonDMAMemory *mem, const DMATransfer *xfer)
{
    for (uint32_t row = 0; row < xfer->height; row++) {
        target_ulong srow = xfer->src + (target_ulong)row * xfer->srcstride;
        target_ulong drow = xfer->dst + (target_ulong)row * xfer->dststride;

        switch (xfer->kind) {
        case DMA_COPY:
            dma_copy(mem, drow, srow, xfer->width);
            break;
        case DMA_FILL:
            dma_fill(mem, drow, xfer->width, xfer->fill_value);
            break;
        case DMA_GATHER:
            srow = dma_ldl(mem, xfer->src + row * GATHER_LIST_ENTRY_SIZE);
            dma_copy(mem, drow, srow, xfer->width);
            break;
        case DMA_L2FETCH:
            /*
             * Cache residency is not observable without an L2 model, but
             * the rows must still be readable.
             */
            dma_probe_range(mem, srow, xfer->width, MMU_DATA_LOAD);
            break;
        default:
            g_assert_not_reached();
        }
    }
}

void hexagon_dma_run_chain(HexagonCPU *cpu, target_ulong desc_va,
                           uintptr_t ra)
{
    HexagonDMAState *dma = &cpu->dma;
    HexagonDMAMemory mem = dma_memory(cpu, ra);
    uint32_t htid = hexagon_dma_htid(cpu);
    uint32_t desc_count = 0;
    uint64_t work = 0;

    /* DMStart and DMResume only act on an idle engine. */
    if (hexagon_dma_version(cpu) == 0) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "hexagon: user DMA is not present on this core\n");
        return;
    }
    if (dma->status != DM0_STATUS_IDLE) {
        return;
    }
    /*
     * The chain runs to completion inside this call, so there is no point at
     * which the guest could observe the engine running.  Setting the run
     * state here would also make a replay after a fault do nothing.
     */
    while (desc_va != 0) {
        DMATransfer xfer = { };
        uint32_t ctrl, desctype, syndrome;
        uint64_t xfer_work;

        if (desc_va % DESC_ALIGNMENT != 0) {
            dma_set_error(cpu, desc_va, DMA_SYNDROME_INVALID_ALIGNMENT);
            return;
        }
        if (desc_count++ == DMA_MAX_CHAIN_DESCRIPTORS) {
            dma_set_error(cpu, desc_va, DMA_SYNDROME_CHAIN_LIMIT);
            return;
        }
        if (dma_range_wraps(desc_va, DESC_TYPE0_SIZE)) {
            dma_set_error(cpu, desc_va, DMA_SYNDROME_MEMORY_ACCESS);
            return;
        }

        /* Leave a terminal state behind if probing faults. */
        dma_stage_fault(dma, desc_va);
        dma_probe_range(&mem, desc_va, DESC_TYPE0_SIZE, MMU_DATA_LOAD);
        dma_probe_range(&mem, desc_va + DESC_OFF_CTRL, sizeof(ctrl),
                        MMU_DATA_STORE);

        dma->desc_ptr = desc_va;
        ctrl = dma_ldl(&mem, desc_va + DESC_OFF_CTRL);
        desctype = (ctrl & DESC_DESCTYPE_MASK) >> DESC_DESCTYPE_SHIFT;

        if (ctrl & DESC_UNSUPPORTED_CTRL_MASK) {
            dma_set_error(cpu, desc_va, DMA_SYNDROME_UNSUPPORTED);
            return;
        }

        switch (desctype) {
        case DESC_DESCTYPE_TYPE0:
            xfer.kind = DMA_COPY;
            xfer.src = dma_ldl(&mem, desc_va + DESC_OFF_SRC);
            xfer.dst = dma_ldl(&mem, desc_va + DESC_OFF_DST);
            xfer.width = ctrl & DESC_LENGTH_MASK;
            xfer.height = 1;
            break;
        case DESC_DESCTYPE_TYPE1:
            if (dma_range_wraps(desc_va, DESC_TYPE1_SIZE)) {
                dma_set_error(cpu, desc_va, DMA_SYNDROME_MEMORY_ACCESS);
                return;
            }
            syndrome = dma_decode_type1(cpu, &mem, desc_va, ctrl, &xfer);
            if (syndrome) {
                dma_set_error(cpu, desc_va, syndrome);
                return;
            }
            break;
        default:
            dma_set_error(cpu, desc_va, DMA_SYNDROME_INVALID_TYPE);
            return;
        }

        /* Every row costs at least one unit, even a zero-width one. */
        xfer_work = (uint64_t)xfer.width * xfer.height + xfer.height;
        if (work + xfer_work > DMA_MAX_CHAIN_WORK) {
            dma_set_error(cpu, desc_va, DMA_SYNDROME_CHAIN_LIMIT);
            return;
        }
        if (!dma_xfer_in_range(&xfer)) {
            dma_set_error(cpu, desc_va, DMA_SYNDROME_UNSUPPORTED);
            return;
        }
        if (xfer.kind == DMA_GATHER && !dma_gather_list_valid(&mem, &xfer)) {
            dma_set_error(cpu, desc_va, DMA_SYNDROME_UNSUPPORTED);
            return;
        }
        work += xfer_work;

        dma_execute(&mem, &xfer);

        /* Mark the descriptor complete before following the chain. */
        dma_stl(&mem, desc_va + DESC_OFF_CTRL, ctrl | DESC_DSTATE_MASK);

        desc_va = dma_ldl(&mem, desc_va + DESC_OFF_NEXT);
        trace_hexagon_dma_desc(htid, dma->desc_ptr, desctype, desc_va);
    }

    dma->status = DM0_STATUS_IDLE;
    dma->syndrome = 0;
    trace_hexagon_dma_done(htid, dma->desc_ptr);
}

void hexagon_dma_link(HexagonCPU *cpu, target_ulong tail_va,
                      target_ulong new_va, uintptr_t ra)
{
    HexagonDMAState *dma = &cpu->dma;
    HexagonDMAMemory mem = dma_memory(cpu, ra);

    trace_hexagon_dma_link(hexagon_dma_htid(cpu), new_va, tail_va);

    if (hexagon_dma_version(cpu) == 0) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "hexagon: user DMA is not present on this core\n");
        return;
    }

    /* DMLink cannot recover an Error engine. */
    if (dma->status == DM0_STATUS_ERROR) {
        return;
    }

    if (tail_va % DESC_ALIGNMENT != 0) {
        dma_set_error(cpu, tail_va, DMA_SYNDROME_INVALID_ALIGNMENT);
        return;
    }
    if (dma_range_wraps(tail_va, DESC_TYPE0_SIZE)) {
        dma_set_error(cpu, tail_va, DMA_SYNDROME_MEMORY_ACCESS);
        return;
    }

    dma_stage_fault(dma, tail_va);
    dma_probe_range(&mem, tail_va + DESC_OFF_NEXT, sizeof(uint32_t),
                    MMU_DATA_STORE);
    dma_stl(&mem, tail_va + DESC_OFF_NEXT, new_va);
    dma->status = DM0_STATUS_IDLE;
}

uint32_t hexagon_dma_pause(HexagonCPU *cpu)
{
    HexagonDMAState *dma = &cpu->dma;
    uint32_t status = dma->status;

    dma->status = DM0_STATUS_IDLE;
    dma->desc_ptr = 0;
    return status;
}

uint32_t hexagon_dma_cfg_read(HexagonCPU *cpu, uint32_t index)
{
    if (index == 0) {
        return cpu->dma.status;
    }
#ifndef CONFIG_USER_ONLY
    if (cpu->globalregs) {
        return hexagon_dma_config_read(cpu->globalregs, index);
    }
#endif
    return 0;
}

void hexagon_dma_cfg_write(HexagonCPU *cpu, uint32_t index, uint32_t value)
{
#ifndef CONFIG_USER_ONLY
    if (cpu->globalregs) {
        hexagon_dma_config_write(cpu->globalregs, index, value);
    }
#endif
}
