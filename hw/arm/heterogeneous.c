/*
 * Heterogeneous machine: one aarch64 cpu and one riscv64 cpu sharing the same
 * memory and devices.
 *
 * This machine is meant to exercise heterogeneous emulation, and requires
 * QEMU to run with several targets enabled:
 *   qemu-system -target aarch64,riscv64 -M heterogeneous
 *
 * Each cpu has its own view of memory. Devices and SRAM are shared, while
 * RAM is private: machine RAM size is fixed (1 GiB), and it is split in two
 * halves, one per cpu, both mapped at the same address.
 *
 * Each cpu has its own interrupt controller, only visible in its view of
 * memory.
 *
 * Memory map (as seen by each cpu):
 *   0x00001000 - 0x00001fff: riscv64 only: boot ROM (firmware reset vector)
 *   0x02000000 - 0x02003fff: riscv64 only: ACLINT MSWI
 *   0x02004000 - 0x0200bfff: riscv64 only: ACLINT MTIMER (10 MHz)
 *   0x08000000 - 0x0800ffff: aarch64 only: GICv3 distributor
 *   0x080a0000 - 0x080bffff: aarch64 only: GICv3 redistributor
 *   0x0c000000 - 0x0c5fffff: riscv64 only: PLIC
 *   0x10000000 - 0x100000ff: UART (16550, one private to each cpu)
 *   0x20000000 - 0x2000ffff: shared SRAM (e.g. for mailboxes)
 *   0x40000000 - 0x5fffffff: private RAM (512 MiB), cpu reset address
 *
 * Interrupts:
 *   aarch64 cpu starts at EL1 (no EL2/EL3), GICv3 has no security extensions.
 *   Generic timer is wired on PPIs (NS EL1 physical timer is INTID 30).
 *   riscv64 cpu has hart ID 1. ACLINT drives MSIP/MTIP, PLIC (contexts: 0 is
 *   M-mode, 1 is S-mode) drives MEIP/SEIP.
 *   UART interrupt is GIC SPI 1 (INTID 33) for aarch64 cpu, and PLIC source
 *   10 for riscv64 cpu.
 *
 * UART of aarch64 cpu is connected to first serial port (-serial), UART of
 * riscv64 cpu to the second.
 *
 * Each cpu lives in its own cluster, so translated code is never shared
 * between them. This is mandatory, since the same physical address holds
 * different content for each cpu.
 *
 * aarch64 cpu boots the image given with -kernel (mandatory), either a Linux
 * kernel or an ELF file. A device tree describing what aarch64 cpu sees is
 * generated, so Linux can boot with its UART as console.
 *
 * riscv64 cpu runs either:
 * - a bare metal image, loaded in its address space with:
 *     -device loader,file=<elf>,cpu-num=1
 * - an OpenSBI fw_dynamic firmware, given with riscv-firmware machine
 *   property. It's loaded at start of riscv64 RAM, and started by a reset
 *   vector in boot ROM, with a device tree describing what riscv64 cpu sees
 *   (placed in last 2 MiB of its RAM). OpenSBI jumps to RAM base + 2 MiB in
 *   S-mode, where Linux kernel given with riscv-kernel property (Image,
 *   gzipped or not) is loaded. Its command line is set with riscv-append.
 *
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/bswap.h"
#include "qemu/target-info.h"
#include "qemu/target-info-qom.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/boards.h"
#include "hw/core/loader.h"
#include "hw/core/cpu.h"
#include "hw/cpu/cluster.h"
#include "hw/char/serial-mm.h"
#include "hw/core/sysbus.h"
#include "hw/arm/boot.h"
#include "hw/arm/bsa.h"
#include "hw/arm/fdt.h"
#include "hw/intc/arm_gicv3.h"
#include "hw/intc/riscv_aclint.h"
#include "hw/intc/sifive_plic.h"
#include "target/arm/cpu-qom.h"
#include "target/arm/gtimer.h"
#include "qobject/qlist.h"
#include "system/address-spaces.h"
#include "system/device_tree.h"
#include <libfdt.h>
#include "system/memory.h"
#include "system/reset.h"
#include "system/system.h"

#define TYPE_HETEROGENEOUS_MACHINE MACHINE_TYPE_NAME("heterogeneous")
OBJECT_DECLARE_SIMPLE_TYPE(HeterogeneousMachineState, HETEROGENEOUS_MACHINE)

/* avoid including target headers, this file is target agnostic */
#define HETEROGENEOUS_ARM_CPU_TYPE      "max-arm-cpu"
#define HETEROGENEOUS_RISCV_CPU_TYPE    "rv64-riscv-cpu"

#define HETEROGENEOUS_UART_BASE         0x10000000
#define HETEROGENEOUS_UART_SIZE         0x100
#define HETEROGENEOUS_UART_BAUDBASE     115200
#define HETEROGENEOUS_SRAM_BASE         0x20000000
#define HETEROGENEOUS_SRAM_SIZE         (64 * KiB)
#define HETEROGENEOUS_RAM_BASE          0x40000000
#define HETEROGENEOUS_RESET_ADDR        HETEROGENEOUS_RAM_BASE
#define HETEROGENEOUS_RAM_SIZE          (1 * GiB)

/* aarch64 interrupt controller */
#define HETEROGENEOUS_GIC_DIST_BASE     0x08000000
#define HETEROGENEOUS_GIC_DIST_SIZE     0x10000
#define HETEROGENEOUS_GIC_REDIST_BASE   0x080a0000
#define HETEROGENEOUS_GIC_REDIST_SIZE   0x20000
#define HETEROGENEOUS_GIC_NUM_SPIS      32
#define HETEROGENEOUS_GIC_UART_SPI      1

/* riscv64 boot */
#define HETEROGENEOUS_RISCV_ROM_BASE    0x00001000
#define HETEROGENEOUS_RISCV_ROM_SIZE    (4 * KiB)
/* firmware at start of RAM, next stage 2 MiB after (rv64 kernel alignment) */
#define HETEROGENEOUS_RISCV_FW_ADDR     HETEROGENEOUS_RAM_BASE
#define HETEROGENEOUS_RISCV_NEXT_ADDR   (HETEROGENEOUS_RAM_BASE + 2 * MiB)
/* device tree in last 2 MiB of riscv64 RAM */
#define HETEROGENEOUS_RISCV_FDT_SPACE   (2 * MiB)

/* riscv64 interrupt controllers */
#define HETEROGENEOUS_RISCV_HARTID      1
#define HETEROGENEOUS_ACLINT_BASE       0x02000000
#define HETEROGENEOUS_ACLINT_MTIMER_BASE \
    (HETEROGENEOUS_ACLINT_BASE + RISCV_ACLINT_SWI_SIZE)
#define HETEROGENEOUS_ACLINT_TIMEBASE   10000000
#define HETEROGENEOUS_PLIC_BASE         0x0c000000
#define HETEROGENEOUS_PLIC_SIZE         0x600000
#define HETEROGENEOUS_PLIC_NUM_SOURCES  32
#define HETEROGENEOUS_PLIC_UART_SOURCE  10

/*
 * riscv interrupt numbers (mip/mie bits), used as riscv cpu gpio inputs.
 * They are architectural, but target/riscv/cpu_bits.h can't be included
 * from target agnostic code.
 */
#define HETEROGENEOUS_RISCV_IRQ_S_SOFT  1
#define HETEROGENEOUS_RISCV_IRQ_M_SOFT  3
#define HETEROGENEOUS_RISCV_IRQ_M_TIMER 7
#define HETEROGENEOUS_RISCV_IRQ_S_EXT   9
#define HETEROGENEOUS_RISCV_IRQ_M_EXT   11

enum {
    HETEROGENEOUS_CLUSTER_ARM,
    HETEROGENEOUS_CLUSTER_RISCV,
    HETEROGENEOUS_NUM_CLUSTERS,
};

struct HeterogeneousMachineState {
    MachineState parent_obj;

    CPUClusterState clusters[HETEROGENEOUS_NUM_CLUSTERS];
    MemoryRegion sram;
    /* per cpu view of memory */
    MemoryRegion cpu_mem[HETEROGENEOUS_NUM_CLUSTERS];
    /* private RAM of each cpu (alias of a part of machine RAM) */
    MemoryRegion cpu_ram[HETEROGENEOUS_NUM_CLUSTERS];
    /* shared devices and memory (alias of system memory) */
    MemoryRegion cpu_shared[HETEROGENEOUS_NUM_CLUSTERS];

    CPUState *cpus[HETEROGENEOUS_NUM_CLUSTERS];
    DeviceState *gic;
    DeviceState *plic;
    struct arm_boot_info bootinfo;
    int fdt_size;

    MemoryRegion riscv_rom;
    char *riscv_firmware;
    char *riscv_kernel;
    char *riscv_append;
};

static const char *const heterogeneous_targets[] = { "aarch64", "riscv64" };

/* types of riscv interrupt controllers, compiled for riscv targets only */
static const char *const heterogeneous_riscv_types[] = {
    TYPE_RISCV_ACLINT_SWI, TYPE_RISCV_ACLINT_MTIMER, TYPE_SIFIVE_PLIC,
};

/*
 * Create view of memory for cpu of cluster @cluster_id:
 * - private RAM: part @cluster_id of machine RAM
 * - everything else: shared, through an alias of system memory
 */
static MemoryRegion *heterogeneous_create_cpu_mem(HeterogeneousMachineState *s,
                                                  unsigned cluster_id)
{
    MachineState *machine = MACHINE(s);
    uint64_t ram_size = machine->ram_size / HETEROGENEOUS_NUM_CLUSTERS;
    g_autofree char *mem_name = g_strdup_printf("cpu-memory%u", cluster_id);
    g_autofree char *ram_name = g_strdup_printf("cpu-ram%u", cluster_id);
    g_autofree char *shared_name = g_strdup_printf("cpu-shared%u", cluster_id);
    MemoryRegion *mem = &s->cpu_mem[cluster_id];

    memory_region_init(mem, OBJECT(s), mem_name, UINT64_MAX);

    memory_region_init_alias(&s->cpu_ram[cluster_id], OBJECT(s), ram_name,
                             machine->ram, cluster_id * ram_size, ram_size);
    memory_region_add_subregion(mem, HETEROGENEOUS_RAM_BASE,
                                &s->cpu_ram[cluster_id]);

    /* lower priority, so private RAM always takes precedence */
    memory_region_init_alias(&s->cpu_shared[cluster_id], OBJECT(s),
                             shared_name, get_system_memory(), 0, UINT64_MAX);
    memory_region_add_subregion_overlap(mem, 0, &s->cpu_shared[cluster_id],
                                        -1);

    return mem;
}

/* cpus are not reset automatically on system reset */
static void heterogeneous_cpu_reset(void *opaque)
{
    cpu_reset(CPU(opaque));
}

static CPUState *heterogeneous_create_cpu(HeterogeneousMachineState *s,
                                          unsigned cluster_id,
                                          const char *cpu_type,
                                          const char *reset_prop,
                                          hwaddr reset_addr)
{
    CPUClusterState *cluster = &s->clusters[cluster_id];
    g_autofree char *cluster_name = g_strdup_printf("cluster%u", cluster_id);
    MemoryRegion *mem = heterogeneous_create_cpu_mem(s, cluster_id);
    Object *cpu;

    object_initialize_child(OBJECT(s), cluster_name, cluster,
                            TYPE_CPU_CLUSTER);
    qdev_prop_set_uint32(DEVICE(cluster), "cluster-id", cluster_id);

    cpu = object_new(cpu_type);
    object_property_add_child(OBJECT(cluster), "cpu", cpu);
    object_unref(cpu);
    object_property_set_uint(cpu, reset_prop, reset_addr, &error_fatal);
    object_property_set_link(cpu, "memory", OBJECT(mem), &error_fatal);
    if (cluster_id == HETEROGENEOUS_CLUSTER_ARM) {
        /* start at EL1, so GIC doesn't need security extensions */
        object_property_set_bool(cpu, "has_el3", false, &error_fatal);
        object_property_set_bool(cpu, "has_el2", false, &error_fatal);
    } else {
        /*
         * riscv interrupt controllers identify harts either with their arch
         * ID (cpu_by_arch_id()) or their cpu index (qemu_get_cpu()). Make both
         * identical, and different from arch ID of arm cpu (MPIDR affinity,
         * 0 here).
         */
        object_property_set_uint(cpu, "mhartid", HETEROGENEOUS_RISCV_HARTID,
                                 &error_fatal);
    }

    /*
     * Realize cluster before its cpu, so cpu->cluster_index is already set
     * when the vcpu thread is created (it's used to compute TB cflags).
     */
    qdev_realize(DEVICE(cluster), NULL, &error_fatal);
    qdev_realize(DEVICE(cpu), NULL, &error_fatal);
    /* arm cpu is reset by arm_load_kernel() reset handler */
    if (cluster_id != HETEROGENEOUS_CLUSTER_ARM) {
        qemu_register_reset(heterogeneous_cpu_reset, cpu);
    }

    s->cpus[cluster_id] = CPU(cpu);
    return CPU(cpu);
}

/* map a device region in private view of memory of a cpu */
static void heterogeneous_map_private(HeterogeneousMachineState *s,
                                      unsigned cluster_id, hwaddr addr,
                                      DeviceState *dev, int n)
{
    memory_region_add_subregion(&s->cpu_mem[cluster_id], addr,
                                sysbus_mmio_get_region(SYS_BUS_DEVICE(dev), n));
}

static void heterogeneous_create_arm_intc(HeterogeneousMachineState *s)
{
    DeviceState *cpudev = DEVICE(s->cpus[HETEROGENEOUS_CLUSTER_ARM]);
    SysBusDevice *gicbusdev;
    QList *redist_region_count;
    /* GIC gpio inputs: SPIs first, then PPIs of each cpu */
    int ppibase = HETEROGENEOUS_GIC_NUM_SPIS;
    const int timer_irq[] = {
        [GTIMER_PHYS] = ARCH_TIMER_NS_EL1_IRQ,
        [GTIMER_VIRT] = ARCH_TIMER_VIRT_IRQ,
        [GTIMER_HYP]  = ARCH_TIMER_NS_EL2_IRQ,
        [GTIMER_SEC]  = ARCH_TIMER_S_EL1_IRQ,
    };

    s->gic = qdev_new(TYPE_ARM_GICV3);
    qdev_prop_set_uint32(s->gic, "revision", 3);
    qdev_prop_set_uint32(s->gic, "num-cpu", 1);
    qdev_prop_set_uint32(s->gic, "first-cpu-index",
                         s->cpus[HETEROGENEOUS_CLUSTER_ARM]->cpu_index);
    /* num-irq counts the 32 internal interrupts (SGIs and PPIs) */
    qdev_prop_set_uint32(s->gic, "num-irq",
                         HETEROGENEOUS_GIC_NUM_SPIS + GIC_INTERNAL);
    redist_region_count = qlist_new();
    qlist_append_int(redist_region_count, 1);
    qdev_prop_set_array(s->gic, "redist-region-count", redist_region_count);

    gicbusdev = SYS_BUS_DEVICE(s->gic);
    sysbus_realize_and_unref(gicbusdev, &error_fatal);
    heterogeneous_map_private(s, HETEROGENEOUS_CLUSTER_ARM,
                              HETEROGENEOUS_GIC_DIST_BASE, s->gic, 0);
    heterogeneous_map_private(s, HETEROGENEOUS_CLUSTER_ARM,
                              HETEROGENEOUS_GIC_REDIST_BASE, s->gic, 1);

    for (unsigned irq = 0; irq < ARRAY_SIZE(timer_irq); irq++) {
        qdev_connect_gpio_out(cpudev, irq,
                              qdev_get_gpio_in(s->gic,
                                               ppibase + timer_irq[irq]));
    }

    /* GIC outputs, for our single cpu: IRQ, FIQ, VIRQ, VFIQ */
    sysbus_connect_irq(gicbusdev, 0, qdev_get_gpio_in(cpudev, ARM_CPU_IRQ));
    sysbus_connect_irq(gicbusdev, 1, qdev_get_gpio_in(cpudev, ARM_CPU_FIQ));
    sysbus_connect_irq(gicbusdev, 2, qdev_get_gpio_in(cpudev, ARM_CPU_VIRQ));
    sysbus_connect_irq(gicbusdev, 3, qdev_get_gpio_in(cpudev, ARM_CPU_VFIQ));
}

/*
 * riscv interrupt controllers are created through QOM only: helpers to create
 * them are compiled for riscv targets only, while this machine is compiled
 * for aarch64.
 */
static void heterogeneous_create_riscv_intc(HeterogeneousMachineState *s)
{
    DeviceState *cpudev = DEVICE(s->cpus[HETEROGENEOUS_CLUSTER_RISCV]);
    DeviceState *swi, *mtimer;

    for (size_t i = 0; i < ARRAY_SIZE(heterogeneous_riscv_types); i++) {
        if (!object_class_by_name(heterogeneous_riscv_types[i])) {
            error_report("device %s is not available",
                         heterogeneous_riscv_types[i]);
            exit(1);
        }
    }

    /* ACLINT: software interrupts (M-mode) */
    swi = qdev_new(TYPE_RISCV_ACLINT_SWI);
    qdev_prop_set_uint32(swi, "hartid-base", HETEROGENEOUS_RISCV_HARTID);
    qdev_prop_set_uint32(swi, "num-harts", 1);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(swi), &error_fatal);
    heterogeneous_map_private(s, HETEROGENEOUS_CLUSTER_RISCV,
                              HETEROGENEOUS_ACLINT_BASE, swi, 0);
    qdev_connect_gpio_out(swi, 0, qdev_get_gpio_in(cpudev,
                                           HETEROGENEOUS_RISCV_IRQ_M_SOFT));

    /* ACLINT: machine timer */
    mtimer = qdev_new(TYPE_RISCV_ACLINT_MTIMER);
    qdev_prop_set_uint32(mtimer, "hartid-base", HETEROGENEOUS_RISCV_HARTID);
    qdev_prop_set_uint32(mtimer, "num-harts", 1);
    qdev_prop_set_uint32(mtimer, "timecmp-base", 0);
    qdev_prop_set_uint32(mtimer, "time-base", RISCV_ACLINT_DEFAULT_MTIME);
    qdev_prop_set_uint32(mtimer, "aperture-size",
                         RISCV_ACLINT_DEFAULT_MTIMER_SIZE);
    qdev_prop_set_uint32(mtimer, "timebase-freq",
                         HETEROGENEOUS_ACLINT_TIMEBASE);
    qdev_prop_set_bit(mtimer, "provide-rdtime", true);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(mtimer), &error_fatal);
    heterogeneous_map_private(s, HETEROGENEOUS_CLUSTER_RISCV,
                              HETEROGENEOUS_ACLINT_MTIMER_BASE, mtimer, 0);
    qdev_connect_gpio_out(mtimer, 0, qdev_get_gpio_in(cpudev,
                                           HETEROGENEOUS_RISCV_IRQ_M_TIMER));

    /* PLIC: external interrupts, M-mode and S-mode contexts */
    s->plic = qdev_new(TYPE_SIFIVE_PLIC);
    qdev_prop_set_string(s->plic, "hart-config", "MS");
    qdev_prop_set_uint32(s->plic, "hartid-base", HETEROGENEOUS_RISCV_HARTID);
    qdev_prop_set_uint32(s->plic, "num-sources",
                         HETEROGENEOUS_PLIC_NUM_SOURCES);
    qdev_prop_set_uint32(s->plic, "num-priorities", 7);
    qdev_prop_set_uint32(s->plic, "priority-base", 0x00);
    qdev_prop_set_uint32(s->plic, "pending-base", 0x1000);
    qdev_prop_set_uint32(s->plic, "enable-base", 0x2000);
    qdev_prop_set_uint32(s->plic, "enable-stride", 0x80);
    qdev_prop_set_uint32(s->plic, "context-base", 0x200000);
    qdev_prop_set_uint32(s->plic, "context-stride", 0x1000);
    qdev_prop_set_uint32(s->plic, "aperture-size", HETEROGENEOUS_PLIC_SIZE);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(s->plic), &error_fatal);
    heterogeneous_map_private(s, HETEROGENEOUS_CLUSTER_RISCV,
                              HETEROGENEOUS_PLIC_BASE, s->plic, 0);
    /* PLIC outputs: S-mode of each hart, then M-mode of each hart */
    qdev_connect_gpio_out(s->plic, 0, qdev_get_gpio_in(cpudev,
                                           HETEROGENEOUS_RISCV_IRQ_S_EXT));
    qdev_connect_gpio_out(s->plic, 1, qdev_get_gpio_in(cpudev,
                                           HETEROGENEOUS_RISCV_IRQ_M_EXT));
}

/*
 * Device tree for aarch64 cpu, describing what it can see (a subset of virt
 * machine). Memory node and /chosen properties are added by arm boot code.
 */
static void heterogeneous_create_fdt(HeterogeneousMachineState *s)
{
    MachineState *ms = MACHINE(s);
    const char timer_compat[] = "arm,armv8-timer\0arm,armv7-timer";
    g_autofree char *gic_name = NULL;
    g_autofree char *uart_name = NULL;
    uint32_t gic_phandle;
    void *fdt;

    fdt = create_device_tree(&s->fdt_size);
    if (!fdt) {
        error_report("create_device_tree() failed");
        exit(1);
    }
    ms->fdt = fdt;

    qemu_fdt_setprop_string(fdt, "/", "compatible", "linux,dummy-virt");
    qemu_fdt_setprop_string(fdt, "/", "model", "QEMU heterogeneous (aarch64)");
    qemu_fdt_setprop_cell(fdt, "/", "#address-cells", 2);
    qemu_fdt_setprop_cell(fdt, "/", "#size-cells", 2);
    qemu_fdt_add_subnode(fdt, "/chosen");

    /* single cpu, MPIDR affinity 0: no enable-method needed */
    qemu_fdt_add_subnode(fdt, "/cpus");
    qemu_fdt_setprop_cell(fdt, "/cpus", "#address-cells", 1);
    qemu_fdt_setprop_cell(fdt, "/cpus", "#size-cells", 0);
    qemu_fdt_add_subnode(fdt, "/cpus/cpu@0");
    qemu_fdt_setprop_string(fdt, "/cpus/cpu@0", "device_type", "cpu");
    qemu_fdt_setprop_string(fdt, "/cpus/cpu@0", "compatible", "arm,armv8");
    qemu_fdt_setprop_cell(fdt, "/cpus/cpu@0", "reg", 0);

    /* GICv3 */
    gic_phandle = qemu_fdt_alloc_phandle(fdt);
    qemu_fdt_setprop_cell(fdt, "/", "interrupt-parent", gic_phandle);
    gic_name = g_strdup_printf("/intc@%x", HETEROGENEOUS_GIC_DIST_BASE);
    qemu_fdt_add_subnode(fdt, gic_name);
    qemu_fdt_setprop_string(fdt, gic_name, "compatible", "arm,gic-v3");
    qemu_fdt_setprop_cell(fdt, gic_name, "#interrupt-cells", 3);
    qemu_fdt_setprop(fdt, gic_name, "interrupt-controller", NULL, 0);
    qemu_fdt_setprop_cell(fdt, gic_name, "#redistributor-regions", 1);
    qemu_fdt_setprop_sized_cells(fdt, gic_name, "reg",
                                 2, HETEROGENEOUS_GIC_DIST_BASE,
                                 2, HETEROGENEOUS_GIC_DIST_SIZE,
                                 2, HETEROGENEOUS_GIC_REDIST_BASE,
                                 2, HETEROGENEOUS_GIC_REDIST_SIZE);
    qemu_fdt_setprop_cell(fdt, gic_name, "phandle", gic_phandle);

    /* generic timer */
    qemu_fdt_add_subnode(fdt, "/timer");
    qemu_fdt_setprop(fdt, "/timer", "compatible",
                     timer_compat, sizeof(timer_compat));
    qemu_fdt_setprop(fdt, "/timer", "always-on", NULL, 0);
    qemu_fdt_setprop_cells(fdt, "/timer", "interrupts",
        GIC_FDT_IRQ_TYPE_PPI, INTID_TO_PPI(ARCH_TIMER_S_EL1_IRQ),
        GIC_FDT_IRQ_FLAGS_LEVEL_HI,
        GIC_FDT_IRQ_TYPE_PPI, INTID_TO_PPI(ARCH_TIMER_NS_EL1_IRQ),
        GIC_FDT_IRQ_FLAGS_LEVEL_HI,
        GIC_FDT_IRQ_TYPE_PPI, INTID_TO_PPI(ARCH_TIMER_VIRT_IRQ),
        GIC_FDT_IRQ_FLAGS_LEVEL_HI,
        GIC_FDT_IRQ_TYPE_PPI, INTID_TO_PPI(ARCH_TIMER_NS_EL2_IRQ),
        GIC_FDT_IRQ_FLAGS_LEVEL_HI);

    /* UART, used as console */
    uart_name = g_strdup_printf("/uart@%x", HETEROGENEOUS_UART_BASE);
    qemu_fdt_add_subnode(fdt, uart_name);
    qemu_fdt_setprop_string(fdt, uart_name, "compatible", "ns16550a");
    qemu_fdt_setprop_sized_cells(fdt, uart_name, "reg",
                                 2, HETEROGENEOUS_UART_BASE,
                                 2, HETEROGENEOUS_UART_SIZE);
    /* baudbase is input clock divided by 16 */
    qemu_fdt_setprop_cell(fdt, uart_name, "clock-frequency",
                          HETEROGENEOUS_UART_BAUDBASE * 16);
    qemu_fdt_setprop_cells(fdt, uart_name, "interrupts",
                           GIC_FDT_IRQ_TYPE_SPI, HETEROGENEOUS_GIC_UART_SPI,
                           GIC_FDT_IRQ_FLAGS_LEVEL_HI);
    qemu_fdt_setprop_string(fdt, "/chosen", "stdout-path", uart_name);
}

static void *heterogeneous_get_dtb(const struct arm_boot_info *binfo,
                                   int *fdt_size)
{
    const HeterogeneousMachineState *s =
        container_of(binfo, HeterogeneousMachineState, bootinfo);

    *fdt_size = s->fdt_size;
    return MACHINE(s)->fdt;
}

/*
 * Device tree for riscv64 cpu, describing what it can see (a subset of riscv
 * virt machine). It's used by OpenSBI and by the next stage (Linux).
 */
static void *heterogeneous_create_riscv_fdt(HeterogeneousMachineState *s,
                                            int *fdt_size)
{
    static const char isa_extensions[] =
        "i\0m\0a\0f\0d\0c\0zicsr\0zifencei";
    static const char clint_compat[] = "sifive,clint0\0riscv,clint0";
    static const char plic_compat[] = "sifive,plic-1.0.0\0riscv,plic0";
    uint64_t ram_size = MACHINE(s)->ram_size / HETEROGENEOUS_NUM_CLUSTERS;
    g_autofree char *cpu_name = NULL;
    g_autofree char *intc_name = NULL;
    g_autofree char *mem_name = NULL;
    g_autofree char *clint_name = NULL;
    g_autofree char *plic_name = NULL;
    g_autofree char *uart_name = NULL;
    uint32_t intc_phandle, plic_phandle;
    void *fdt;

    fdt = create_device_tree(fdt_size);
    if (!fdt) {
        error_report("create_device_tree() failed");
        exit(1);
    }

    qemu_fdt_setprop_string(fdt, "/", "compatible", "riscv-virtio");
    qemu_fdt_setprop_string(fdt, "/", "model", "QEMU heterogeneous (riscv64)");
    qemu_fdt_setprop_cell(fdt, "/", "#address-cells", 2);
    qemu_fdt_setprop_cell(fdt, "/", "#size-cells", 2);
    qemu_fdt_add_subnode(fdt, "/chosen");

    mem_name = g_strdup_printf("/memory@%x", HETEROGENEOUS_RAM_BASE);
    qemu_fdt_add_subnode(fdt, mem_name);
    qemu_fdt_setprop_string(fdt, mem_name, "device_type", "memory");
    qemu_fdt_setprop_sized_cells(fdt, mem_name, "reg",
                                 2, HETEROGENEOUS_RAM_BASE, 2, ram_size);

    /* single hart */
    qemu_fdt_add_subnode(fdt, "/cpus");
    qemu_fdt_setprop_cell(fdt, "/cpus", "#address-cells", 1);
    qemu_fdt_setprop_cell(fdt, "/cpus", "#size-cells", 0);
    qemu_fdt_setprop_cell(fdt, "/cpus", "timebase-frequency",
                          HETEROGENEOUS_ACLINT_TIMEBASE);
    cpu_name = g_strdup_printf("/cpus/cpu@%d", HETEROGENEOUS_RISCV_HARTID);
    qemu_fdt_add_subnode(fdt, cpu_name);
    qemu_fdt_setprop_string(fdt, cpu_name, "device_type", "cpu");
    qemu_fdt_setprop_string(fdt, cpu_name, "compatible", "riscv");
    qemu_fdt_setprop_cell(fdt, cpu_name, "reg", HETEROGENEOUS_RISCV_HARTID);
    qemu_fdt_setprop_string(fdt, cpu_name, "status", "okay");
    qemu_fdt_setprop_string(fdt, cpu_name, "riscv,isa",
                            "rv64imafdc_zicsr_zifencei");
    qemu_fdt_setprop_string(fdt, cpu_name, "riscv,isa-base", "rv64i");
    qemu_fdt_setprop(fdt, cpu_name, "riscv,isa-extensions",
                     isa_extensions, sizeof(isa_extensions));
    qemu_fdt_setprop_string(fdt, cpu_name, "mmu-type", "riscv,sv39");

    intc_phandle = qemu_fdt_alloc_phandle(fdt);
    intc_name = g_strdup_printf("%s/interrupt-controller", cpu_name);
    qemu_fdt_add_subnode(fdt, intc_name);
    qemu_fdt_setprop_string(fdt, intc_name, "compatible", "riscv,cpu-intc");
    qemu_fdt_setprop_cell(fdt, intc_name, "#interrupt-cells", 1);
    qemu_fdt_setprop(fdt, intc_name, "interrupt-controller", NULL, 0);
    qemu_fdt_setprop_cell(fdt, intc_name, "phandle", intc_phandle);

    /* ACLINT MSWI + MTIMER have the same layout as a SiFive CLINT */
    clint_name = g_strdup_printf("/clint@%x", HETEROGENEOUS_ACLINT_BASE);
    qemu_fdt_add_subnode(fdt, clint_name);
    qemu_fdt_setprop(fdt, clint_name, "compatible",
                     clint_compat, sizeof(clint_compat));
    qemu_fdt_setprop_sized_cells(fdt, clint_name, "reg",
        2, HETEROGENEOUS_ACLINT_BASE,
        2, RISCV_ACLINT_SWI_SIZE + RISCV_ACLINT_DEFAULT_MTIMER_SIZE);
    qemu_fdt_setprop_cells(fdt, clint_name, "interrupts-extended",
                           intc_phandle, HETEROGENEOUS_RISCV_IRQ_M_SOFT,
                           intc_phandle, HETEROGENEOUS_RISCV_IRQ_M_TIMER);

    /* PLIC: context 0 is M-mode, context 1 is S-mode */
    plic_phandle = qemu_fdt_alloc_phandle(fdt);
    plic_name = g_strdup_printf("/plic@%x", HETEROGENEOUS_PLIC_BASE);
    qemu_fdt_add_subnode(fdt, plic_name);
    qemu_fdt_setprop(fdt, plic_name, "compatible",
                     plic_compat, sizeof(plic_compat));
    qemu_fdt_setprop_sized_cells(fdt, plic_name, "reg",
                                 2, HETEROGENEOUS_PLIC_BASE,
                                 2, HETEROGENEOUS_PLIC_SIZE);
    qemu_fdt_setprop_cell(fdt, plic_name, "#interrupt-cells", 1);
    qemu_fdt_setprop_cell(fdt, plic_name, "#address-cells", 0);
    qemu_fdt_setprop(fdt, plic_name, "interrupt-controller", NULL, 0);
    /* source 0 is reserved */
    qemu_fdt_setprop_cell(fdt, plic_name, "riscv,ndev",
                          HETEROGENEOUS_PLIC_NUM_SOURCES - 1);
    qemu_fdt_setprop_cells(fdt, plic_name, "interrupts-extended",
                           intc_phandle, HETEROGENEOUS_RISCV_IRQ_M_EXT,
                           intc_phandle, HETEROGENEOUS_RISCV_IRQ_S_EXT);
    qemu_fdt_setprop_cell(fdt, plic_name, "phandle", plic_phandle);

    /* UART, used as console */
    uart_name = g_strdup_printf("/uart@%x", HETEROGENEOUS_UART_BASE);
    qemu_fdt_add_subnode(fdt, uart_name);
    qemu_fdt_setprop_string(fdt, uart_name, "compatible", "ns16550a");
    qemu_fdt_setprop_sized_cells(fdt, uart_name, "reg",
                                 2, HETEROGENEOUS_UART_BASE,
                                 2, HETEROGENEOUS_UART_SIZE);
    qemu_fdt_setprop_cell(fdt, uart_name, "clock-frequency",
                          HETEROGENEOUS_UART_BAUDBASE * 16);
    qemu_fdt_setprop_cell(fdt, uart_name, "interrupt-parent", plic_phandle);
    qemu_fdt_setprop_cell(fdt, uart_name, "interrupts",
                          HETEROGENEOUS_PLIC_UART_SOURCE);
    qemu_fdt_setprop_string(fdt, "/chosen", "stdout-path", uart_name);
    if (s->riscv_append) {
        qemu_fdt_setprop_string(fdt, "/chosen", "bootargs", s->riscv_append);
    }

    return fdt;
}

/*
 * Boot riscv64 cpu with an OpenSBI fw_dynamic firmware, like riscv virt
 * machine does. Everything is loaded in the address space of riscv64 cpu.
 */
static void heterogeneous_boot_riscv(HeterogeneousMachineState *s)
{
    MachineState *ms = MACHINE(s);
    AddressSpace *as =
        cpu_get_address_space(s->cpus[HETEROGENEOUS_CLUSTER_RISCV], 0);
    uint64_t ram_size = ms->ram_size / HETEROGENEOUS_NUM_CLUSTERS;
    hwaddr fdt_addr = HETEROGENEOUS_RAM_BASE + ram_size -
                      HETEROGENEOUS_RISCV_FDT_SPACE;
    /* fw_dynamic_info64, see include/hw/riscv/boot_opensbi.h */
    enum {
        DINFO_MAGIC, DINFO_VERSION, DINFO_NEXT_ADDR, DINFO_NEXT_MODE,
        DINFO_OPTIONS, DINFO_BOOT_HART, DINFO_NUM,
    };
    const uint64_t dinfo[DINFO_NUM] = {
        [DINFO_MAGIC] = 0x4942534f,
        [DINFO_VERSION] = 2,
        [DINFO_NEXT_ADDR] = HETEROGENEOUS_RISCV_NEXT_ADDR,
        [DINFO_NEXT_MODE] = 1, /* S-mode */
        [DINFO_OPTIONS] = 0,
        [DINFO_BOOT_HART] = HETEROGENEOUS_RISCV_HARTID,
    };
    /* reset vector, followed by its data, then by fw_dynamic_info */
    uint32_t reset_vec[10 + 2 * DINFO_NUM];
    ssize_t size;
    int fdt_size;
    void *fdt;

    /* boot ROM, private to riscv64 cpu */
    memory_region_init_rom(&s->riscv_rom, NULL, "heterogeneous.riscv-rom",
                           HETEROGENEOUS_RISCV_ROM_SIZE, &error_fatal);
    memory_region_add_subregion(&s->cpu_mem[HETEROGENEOUS_CLUSTER_RISCV],
                                HETEROGENEOUS_RISCV_ROM_BASE, &s->riscv_rom);

    /* firmware */
    size = load_image_targphys_as(s->riscv_firmware,
                                  HETEROGENEOUS_RISCV_FW_ADDR,
                                  HETEROGENEOUS_RISCV_NEXT_ADDR -
                                  HETEROGENEOUS_RISCV_FW_ADDR, as, NULL);
    if (size < 0) {
        error_report("could not load riscv64 firmware '%s'",
                     s->riscv_firmware);
        exit(1);
    }

    /* kernel, started by firmware */
    if (s->riscv_kernel) {
        uint64_t max_size = fdt_addr - HETEROGENEOUS_RISCV_NEXT_ADDR;
        uint8_t *buffer;

        size = load_image_gzipped_buffer(s->riscv_kernel, max_size, &buffer);
        if (size >= 0) {
            rom_add_blob_fixed_as("riscv-kernel", buffer, size,
                                  HETEROGENEOUS_RISCV_NEXT_ADDR, as);
            g_free(buffer);
        } else {
            size = load_image_targphys_as(s->riscv_kernel,
                                          HETEROGENEOUS_RISCV_NEXT_ADDR,
                                          max_size, as, NULL);
        }
        if (size < 0) {
            error_report("could not load riscv64 kernel '%s'",
                         s->riscv_kernel);
            exit(1);
        }
    }

    /* device tree */
    fdt = heterogeneous_create_riscv_fdt(s, &fdt_size);
    g_assert(fdt_pack(fdt) == 0);
    fdt_size = fdt_totalsize(fdt);
    /* OpenSBI expands device tree in place, keep it in its own space */
    g_assert(fdt_size < HETEROGENEOUS_RISCV_FDT_SPACE / 2);
    rom_add_blob_fixed_as("riscv-dtb", fdt, fdt_size, fdt_addr, as);
    g_free(fdt);

    /*
     * Reset vector (from hw/riscv/boot.c), entered in M-mode:
     * a0 = hart ID, a1 = device tree, a2 = fw_dynamic_info
     */
    reset_vec[0] = cpu_to_le32(0x00000297);   /* 1: auipc t0, %pcrel_hi(dinfo) */
    reset_vec[1] = cpu_to_le32(0x02828613);   /*    addi  a2, t0, %pcrel_lo(1b) */
    reset_vec[2] = cpu_to_le32(0xf1402573);   /*    csrr  a0, mhartid */
    reset_vec[3] = cpu_to_le32(0x0202b583);   /*    ld    a1, 32(t0) */
    reset_vec[4] = cpu_to_le32(0x0182b283);   /*    ld    t0, 24(t0) */
    reset_vec[5] = cpu_to_le32(0x00028067);   /*    jr    t0 */
    stq_le_p(&reset_vec[6], HETEROGENEOUS_RISCV_FW_ADDR); /* start */
    stq_le_p(&reset_vec[8], fdt_addr);                     /* fdt address */
    for (int i = 0; i < DINFO_NUM; i++) {                  /* dinfo */
        stq_le_p(&reset_vec[10 + 2 * i], dinfo[i]);
    }
    rom_add_blob_fixed_as("riscv-reset-vec", reset_vec, sizeof(reset_vec),
                          HETEROGENEOUS_RISCV_ROM_BASE, as);
}

static void heterogeneous_init(MachineState *machine)
{
    HeterogeneousMachineState *s = HETEROGENEOUS_MACHINE(machine);
    MemoryRegion *sysmem = get_system_memory();

    for (size_t i = 0; i < ARRAY_SIZE(heterogeneous_targets); i++) {
        if (!target_info_qom_find_target(heterogeneous_targets[i])) {
            error_report("machine %s requires target %s to be enabled "
                         "(use -target aarch64,riscv64)",
                         MACHINE_GET_CLASS(machine)->name,
                         heterogeneous_targets[i]);
            exit(1);
        }
    }

    if (!machine->kernel_filename) {
        error_report("machine %s requires a kernel for aarch64 cpu "
                     "(use -kernel)", MACHINE_GET_CLASS(machine)->name);
        exit(1);
    }

    if ((s->riscv_kernel || s->riscv_append) && !s->riscv_firmware) {
        error_report("machine %s requires riscv-firmware to boot riscv64 "
                     "kernel", MACHINE_GET_CLASS(machine)->name);
        exit(1);
    }

    if (machine->ram_size != HETEROGENEOUS_RAM_SIZE) {
        error_report("machine %s requires exactly %" PRIu64 " MiB of RAM",
                     MACHINE_GET_CLASS(machine)->name,
                     (uint64_t)HETEROGENEOUS_RAM_SIZE / MiB);
        exit(1);
    }

    /*
     * Shared memory and devices are mapped in system memory, and each cpu
     * sees them through an alias. RAM is not mapped in system memory, and
     * each cpu only sees its own part.
     */
    memory_region_init_ram(&s->sram, NULL, "heterogeneous.sram",
                           HETEROGENEOUS_SRAM_SIZE, &error_fatal);
    memory_region_add_subregion(sysmem, HETEROGENEOUS_SRAM_BASE, &s->sram);

    /* cpus: index 0 is aarch64, index 1 is riscv64 */
    heterogeneous_create_cpu(s, HETEROGENEOUS_CLUSTER_ARM,
                             HETEROGENEOUS_ARM_CPU_TYPE, "rvbar",
                             HETEROGENEOUS_RESET_ADDR);
    /* with a firmware, riscv64 cpu starts from boot ROM */
    heterogeneous_create_cpu(s, HETEROGENEOUS_CLUSTER_RISCV,
                             HETEROGENEOUS_RISCV_CPU_TYPE, "resetvec",
                             s->riscv_firmware ? HETEROGENEOUS_RISCV_ROM_BASE
                                               : HETEROGENEOUS_RESET_ADDR);
    g_assert(s->cpus[HETEROGENEOUS_CLUSTER_RISCV]->cpu_index ==
             HETEROGENEOUS_RISCV_HARTID);

    /* interrupt controllers, private to each cpu */
    heterogeneous_create_arm_intc(s);
    heterogeneous_create_riscv_intc(s);

    /*
     * devices: each cpu has its own UART, at the same address, so their
     * output is never mixed
     */
    serial_mm_init(&s->cpu_mem[HETEROGENEOUS_CLUSTER_ARM],
                   HETEROGENEOUS_UART_BASE, 0,
                   qdev_get_gpio_in(s->gic, HETEROGENEOUS_GIC_UART_SPI),
                   HETEROGENEOUS_UART_BAUDBASE, serial_hd(0),
                   DEVICE_LITTLE_ENDIAN);
    serial_mm_init(&s->cpu_mem[HETEROGENEOUS_CLUSTER_RISCV],
                   HETEROGENEOUS_UART_BASE, 0,
                   qdev_get_gpio_in(s->plic, HETEROGENEOUS_PLIC_UART_SOURCE),
                   HETEROGENEOUS_UART_BAUDBASE, serial_hd(1),
                   DEVICE_LITTLE_ENDIAN);

    /* aarch64 cpu boots kernel, loaded in its private RAM */
    s->bootinfo.ram_size = machine->ram_size / HETEROGENEOUS_NUM_CLUSTERS;
    s->bootinfo.loader_start = HETEROGENEOUS_RAM_BASE;
    s->bootinfo.board_id = -1;
    /*
     * DTB location for ELF images loaded at start of RAM (Linux kernels get
     * it placed after kernel and initrd).
     */
    s->bootinfo.dtb_start = HETEROGENEOUS_RAM_BASE + s->bootinfo.ram_size -
                            2 * MiB;
    s->bootinfo.get_dtb = heterogeneous_get_dtb;
    heterogeneous_create_fdt(s);
    arm_load_kernel(ARM_CPU(s->cpus[HETEROGENEOUS_CLUSTER_ARM]), machine,
                    &s->bootinfo);

    if (s->riscv_firmware) {
        heterogeneous_boot_riscv(s);
    }
}

static char *heterogeneous_get_riscv_firmware(Object *obj, Error **errp)
{
    return g_strdup(HETEROGENEOUS_MACHINE(obj)->riscv_firmware);
}

static void heterogeneous_set_riscv_firmware(Object *obj, const char *value,
                                             Error **errp)
{
    HeterogeneousMachineState *s = HETEROGENEOUS_MACHINE(obj);

    g_free(s->riscv_firmware);
    s->riscv_firmware = g_strdup(value);
}

static char *heterogeneous_get_riscv_kernel(Object *obj, Error **errp)
{
    return g_strdup(HETEROGENEOUS_MACHINE(obj)->riscv_kernel);
}

static void heterogeneous_set_riscv_kernel(Object *obj, const char *value,
                                           Error **errp)
{
    HeterogeneousMachineState *s = HETEROGENEOUS_MACHINE(obj);

    g_free(s->riscv_kernel);
    s->riscv_kernel = g_strdup(value);
}

static char *heterogeneous_get_riscv_append(Object *obj, Error **errp)
{
    return g_strdup(HETEROGENEOUS_MACHINE(obj)->riscv_append);
}

static void heterogeneous_set_riscv_append(Object *obj, const char *value,
                                           Error **errp)
{
    HeterogeneousMachineState *s = HETEROGENEOUS_MACHINE(obj);

    g_free(s->riscv_append);
    s->riscv_append = g_strdup(value);
}

static void heterogeneous_machine_class_init(ObjectClass *oc,
                                             const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "Heterogeneous machine with an aarch64 and a riscv64 cpu";
    mc->init = heterogeneous_init;
    mc->min_cpus = 2;
    mc->max_cpus = 2;
    mc->default_cpus = 2;
    mc->default_ram_size = HETEROGENEOUS_RAM_SIZE;
    mc->default_ram_id = "heterogeneous.ram";
    mc->minimum_page_bits = 12;
    mc->no_parallel = 1;
    mc->no_floppy = 1;
    mc->no_cdrom = 1;

    object_class_property_add_str(oc, "riscv-firmware",
                                  heterogeneous_get_riscv_firmware,
                                  heterogeneous_set_riscv_firmware);
    object_class_property_set_description(oc, "riscv-firmware",
        "OpenSBI fw_dynamic firmware for riscv64 cpu");
    object_class_property_add_str(oc, "riscv-kernel",
                                  heterogeneous_get_riscv_kernel,
                                  heterogeneous_set_riscv_kernel);
    object_class_property_set_description(oc, "riscv-kernel",
        "Linux kernel for riscv64 cpu, started by riscv-firmware");
    object_class_property_add_str(oc, "riscv-append",
                                  heterogeneous_get_riscv_append,
                                  heterogeneous_set_riscv_append);
    object_class_property_set_description(oc, "riscv-append",
        "Linux kernel command line for riscv64 cpu");
}

static bool heterogeneous_machine_is_available(void)
{
    /* machines are only checked against primary target */
    return target_heterogeneous();
}

static const TypeInfo heterogeneous_machine_type = {
    .name = TYPE_HETEROGENEOUS_MACHINE,
    .parent = TYPE_MACHINE,
    .instance_size = sizeof(HeterogeneousMachineState),
    .class_init = heterogeneous_machine_class_init,
    .is_available = heterogeneous_machine_is_available,
};

static void heterogeneous_machine_register_types(void)
{
    type_register_static(&heterogeneous_machine_type);
}

type_init(heterogeneous_machine_register_types)
