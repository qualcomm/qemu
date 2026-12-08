/*
 * Board-construction helpers shared by the Hexagon machines.
 *
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_HEXAGON_HEX_BOARD_H
#define HW_HEXAGON_HEX_BOARD_H

#include "hw/hexagon/hexagon.h"

/* The L2VIC interrupt specifiers of the 32 per-cpu lines precede its lines. */
#define HEX_BOARD_L2VIC_SPI_BASE 32

/*
 * Create the device tree with its root, /soc and /chosen (including an
 * rng-seed) nodes.  Returns its size in @fdt_size.
 */
void hex_board_create_fdt(MachineState *ms, const char *model,
                          const char *compatible, int *fdt_size);

/*
 * The input a device's interrupt line goes to: the L2VIC's, or the virtual
 * interrupt controller's of a guest that has QEMU as its monitor.
 */
qemu_irq hex_board_irq(HexagonCommonMachineState *hms, int irq);

/* Add the L2VIC node and make it the interrupt parent of /soc. */
int32_t hex_board_fdt_add_l2vic(MachineState *ms,
                                const struct hexagon_machine_config *cfg);

/* Add the /soc/vtcm and /soc/hvx nodes, for what the config provides. */
void hex_board_fdt_add_hvx(MachineState *ms,
                           const struct hexagon_machine_config *cfg);

/* Add one /cpus/cpu@N node per CPU of the machine. */
void hex_board_fdt_add_cpus(MachineState *ms);

/* Create the L2 TCM RAM, if the config has any. */
void hex_board_create_tcm(const struct hexagon_machine_config *cfg,
                          MemoryRegion *tcm);

/* Create the PL011 console and its fixed clock, and describe them. */
void hex_board_create_uart(MachineState *ms, hwaddr base, hwaddr size,
                           int irq, int32_t l2vic_phandle);

/* Create @count virtio-mmio transports on consecutive lines and slots. */
void hex_board_create_virtio(MachineState *ms, hwaddr base, hwaddr size,
                             int irq_base, int count,
                             int32_t l2vic_phandle);

/*
 * Load an ELF for the guest and return its entry point.  If @translate is
 * given it maps the ELF's addresses.  The highest address used is returned
 * in @high, if non-NULL.  Exits on failure.
 */
uint64_t hex_board_load_elf(const char *filename,
                            uint64_t (*translate)(void *opaque, uint64_t addr),
                            void *opaque, uint64_t *high);

/*
 * Load the kernel named by -kernel for a guest of the Hexagon VM host.  Linux
 * links the physical addresses of its ELF as offsets from the start of its
 * RAM, and works out where it runs for itself, so @load_addr, the physical
 * address that its first byte goes to, is added to them; zero loads the ELF
 * as linked.  A file that is not an ELF is a flat image: it is loaded at
 * @load_addr, at most @max_size bytes of it.  The highest address used is
 * returned in @high, if non-NULL.  Returns the lowest address used, where a
 * kernel starts.  Exits on failure.
 */
uint64_t hex_board_load_kernel(const char *filename, hwaddr load_addr,
                               hwaddr max_size, uint64_t *high);

/* The most RAM that a guest of the Hexagon VM host maps for its kernel. */
#define HEX_BOARD_MAX_KERNEL_RAM (896 * MiB)

/* Add a /memory node for @size bytes of RAM at @base. */
void hex_board_fdt_add_memory(MachineState *ms, hwaddr base, hwaddr size);

/*
 * Add the node that tells a guest's timer driver which interrupt to expect.
 * The Hexagon VM host provides the timer itself through hypercalls, so
 * nothing backs the window at @base.
 */
void hex_board_fdt_add_vm_timer(MachineState *ms, hwaddr base, hwaddr size,
                                int irq);

/*
 * Boot a guest kernel through the Hexagon VM host firmware (H2).  Load the
 * firmware ELF @firmware as it is linked and the kernel named by -kernel, as
 * hex_board_load_kernel() does with @kernel_load_offset as the address that
 * its first byte goes to.  Place the device tree, whose size is @fdt_size, after
 * the kernel, and the -initrd after that, in the RAM that spans from
 * @ddr_base for the machine's RAM size.  Write a boot stub at @stub_base that
 * passes the device tree address in r1:r0 and enters the firmware, and return
 * @stub_base, where CPU 0 starts.  The device tree address is returned in
 * @fdt_addr.  Exits on failure.
 */
uint64_t hex_board_load_vm_guest(MachineState *ms, const char *firmware,
                                 hwaddr ddr_base, hwaddr kernel_load_offset,
                                 hwaddr stub_base, int fdt_size,
                                 hwaddr *fdt_addr);

/*
 * Reject -initrd unless the guest has a Hexagon VM host, which is when
 * @firmware is set, or QEMU is the host, and -kernel is given.
 */
void hex_board_check_initrd(MachineState *ms, bool firmware);

/* Copy the device tree to @addr and refresh its rng-seed on reset. */
void hex_board_load_fdt(MachineState *ms, int fdt_size, hwaddr addr);

/*
 * Create the machine's CPUs, with CPU 0 starting at @start if @have_start,
 * and realize the cluster.
 */
void hex_board_create_cpus(MachineState *ms, bool have_start, uint64_t start,
                           uint32_t dma_version);

#endif /* HW_HEXAGON_HEX_BOARD_H */
