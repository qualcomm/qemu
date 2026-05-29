#
# libqemu exported functions and types
#
# Copyright (c) 2019 Luc Michel <luc.michel@greensocs.com>
# Copyright (c) 2023-2026 Qualcomm Innovation Center, Inc. All Rights Reserved.
#
# This program is free software; you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation, either version 2 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License along
# with this program; if not, see <http://www.gnu.org/licenses/>.
#

ExportedType('QemuError', 'Error')
PrivateInclude('libqemu/wrappers/error.h')
ExportedFct('error_get_pretty', 'const char *', ['const Error *'],
            priv = 'libqemu_error_get_pretty')

PrivateInclude('libqemu/wrappers/virgl.h')
ExportedFct('virgl_has_blob', 'bool', [], priv = 'libqemu_virgl_has_blob')

PrivateInclude('libqemu/wrappers/iothread.h')
PrivateInclude('qemu/main-loop.h')
ExportedFct('qemu_mutex_lock_iothread', 'void', [], priv = 'libqemu_mutex_lock_iothread')
ExportedFct('qemu_mutex_unlock_iothread', 'void', [],
            priv = 'libqemu_mutex_unlock_iothread')
ExportedFct('qemu_iothread_locked', 'bool', [],
            priv = 'libqemu_iothread_locked')

PrivateInclude('libqemu/wrappers/rcu.h')
ExportedFct('rcu_read_lock', 'void', [], priv = 'libqemu_rcu_read_lock')
ExportedFct('rcu_read_unlock', 'void', [], priv = 'libqemu_rcu_read_unlock')

ExportedFct('system_reset', 'void', [], priv = 'libqemu_system_reset')

PrivateInclude('qom/object.h')

ExportedType('QemuObject', 'Object')
ExportedFct('object_new', 'Object *', [ 'const char *' ], iothread_locked = True)

ExportedFct('object_ref', 'void', [ 'Object *' ])

ExportedFct('object_unref', 'void', [ 'Object *' ], iothread_locked = True)

ExportedFct('object_property_set_str' , 'void',
        [ 'Object *', 'const char *', 'const char *', 'Error **' ], on_iothread = True)

ExportedFct('object_property_set_link', 'void',
        [ 'Object *', 'const char *'  , 'Object *'  , 'Error **' ], on_iothread = True)

ExportedFct('object_property_set_bool', 'void',
        [ 'Object *', 'const char *'  ,'bool'       , 'Error **' ], on_iothread = True)

ExportedFct('object_property_set_int' , 'void',
        [ 'Object *', 'const char *'  , 'int64_t'   , 'Error **' ], on_iothread = True)

ExportedFct('object_property_set_uint', 'void',
        [ 'Object *', 'const char *'  , 'uint64_t'  , 'Error **' ], on_iothread = True)

ExportedFct('object_property_add_child', 'void',
        [ 'Object *', 'const char *', 'Object *' ], iothread_locked = True)

ExportedFct('object_get_root', 'Object *', [])

ExportedFct('object_property_parse', 'bool',
        ['Object *', 'const char *', 'const char *', 'Error **'],
        iothread_locked = True)

ExportedFct('object_property_get_str' , 'const char *',
        [ 'Object *', 'const char *', 'Error **' ], iothread_locked = True)

ExportedFct('object_property_get_bool', 'bool',
        [ 'Object *', 'const char *' , 'Error **' ], iothread_locked = True)

ExportedFct('object_property_get_int' , 'int',
        [ 'Object *', 'const char *', 'Error **' ], iothread_locked = True)

ExportedFct('object_property_get_uint', 'uint64_t',
        [ 'Object *', 'const char *', 'Error **' ], iothread_locked = True)

ExportedFct('object_property_get_link', 'Object *',
        ['Object *', 'const char *', 'Error **'],
        iothread_locked = True)

PublicInclude('libqemu/wrappers/memory.h')
PublicInclude('exec/hwaddr.h')
PublicInclude('exec/memattrs.h')

PrivateInclude('system/memory.h')

ExportedType('QemuMemoryRegion', 'MemoryRegion')
ExportedType('QemuMemoryRegionOps', 'MemoryRegionOps')
ExportedType('QemuIOMMUMemoryRegion', 'IOMMUMemoryRegion')
ExportedType('QemuIOMMUTLBEntry', 'IOMMUTLBEntry')

ExportedFct('memory_region_new', 'MemoryRegion *', [], priv = 'libqemu_memory_region_new')

ExportedFct('memory_region_init', 'void',
        [ 'MemoryRegion *', 'Object *', 'const char *', 'uint64_t' ])

ExportedFct('memory_region_init_io', 'void',
        [ 'MemoryRegion *', 'Object *', 'const MemoryRegionOps *',
            'void *', 'const char *', 'uint64_t' ], priv = 'libqemu_memory_region_init_io')

ExportedFct('memory_region_init_ram_ptr', 'void',
        [ 'MemoryRegion *', 'Object *', 'const char *', 'uint64_t', 'void *' ],
        iothread_locked = True)

ExportedFct('iommu_memory_region_new', 'IOMMUMemoryRegion *',
        [], priv = 'libqemu_iommu_memory_region_new',
        iothread_locked = True)

ExportedFct('iommu_memory_region_init', 'void',
        [ 'IOMMUMemoryRegion *', 'Object *', 'const char *', 'uint64_t'],
        priv = 'libqemu_iommu_memory_region_init',
        iothread_locked = True)

ExportedFct('iommu_unmap', 'void',
        [ 'IOMMUMemoryRegion *', 'IOMMUTLBEntry *', ],
        priv = 'libqemu_iommu_unmap')

ExportedFct('memory_region_iommu_get_min_page_size', 'uint64_t',
        [ 'IOMMUMemoryRegion *'])

ExportedFct('memory_region_init_alias', 'void',
        [ 'MemoryRegion *', 'Object *', 'const char *', 'MemoryRegion *', 'hwaddr', 'uint64_t' ])

ExportedFct('memory_region_add_subregion', 'void',
        [ 'MemoryRegion *', 'hwaddr', 'MemoryRegion *' ],
        priv = 'libqemu_memory_region_add_subregion',
        iothread_locked = True)

ExportedFct('memory_region_add_subregion_overlap', 'void',
        [ 'MemoryRegion *', 'hwaddr' , 'MemoryRegion *', 'int' ], iothread_locked = True)

ExportedFct('memory_region_del_subregion', 'void',
        [ 'MemoryRegion *', 'MemoryRegion *' ],
        priv = 'libqemu_memory_region_del_subregion',
        iothread_locked = True)

ExportedFct('memory_region_dispatch_read', 'MemTxResult',
        [ 'MemoryRegion *', 'hwaddr', 'uint64_t *', 'unsigned int', 'MemTxAttrs' ],
        priv = 'libqemu_memory_region_dispatch_read',
        iothread_locked = True)

ExportedFct('memory_region_dispatch_write', 'MemTxResult',
        [ 'MemoryRegion *', 'hwaddr', 'uint64_t', 'unsigned int', 'MemTxAttrs' ],
        priv = 'libqemu_memory_region_dispatch_write',
        iothread_locked = True)

ExportedFct('libqemu_memory_region_set_fd', 'void',
        [ 'MemoryRegion *', 'int' ], iothread_locked = True)

ExportedFct('memory_region_size', 'uint64_t', [ 'MemoryRegion *' ])

ExportedFct('memory_region_set_ops', 'void', [ 'MemoryRegion *', 'const MemoryRegionOps *'], priv = 'libqemu_memory_region_set_ops')

ExportedFct('mr_ops_new', 'MemoryRegionOps *', [], priv = 'libqemu_mr_ops_new')

ExportedFct('mr_ops_free', 'void', [ 'MemoryRegionOps *' ], priv = 'libqemu_mr_ops_free')

ExportedFct('mr_ops_set_read_cb', 'void',
        [ 'MemoryRegionOps *', 'LibQemuMrReadCb' ], priv = 'libqemu_mr_ops_set_read_cb')

ExportedFct('mr_ops_set_write_cb', 'void',
        [ 'MemoryRegionOps *', 'LibQemuMrWriteCb' ], priv = 'libqemu_mr_ops_set_write_cb')

ExportedFct('mr_ops_set_max_access_size', 'void',
        [ 'MemoryRegionOps *', 'unsigned' ], priv = 'libqemu_mr_ops_max_access_size')

ExportedType('QemuAddressSpace', 'AddressSpace')
ExportedFct('address_space_new', 'AddressSpace *', [], priv = 'libqemu_address_space_new')
ExportedFct('address_space_free', 'void', [ 'AddressSpace *' ], priv = 'libqemu_address_space_free')
ExportedFct('address_space_init', 'void', [ 'AddressSpace *', 'MemoryRegion *', 'const char *' ])
ExportedFct('address_space_destroy', 'void', [ 'AddressSpace *' ], iothread_locked = True)
ExportedFct('address_space_read', 'MemTxResult', [ 'AddressSpace *', 'hwaddr', 'MemTxAttrs', 'void *', 'hwaddr' ])
ExportedFct('address_space_write', 'MemTxResult', [ 'AddressSpace *', 'hwaddr', 'MemTxAttrs', 'const void *', 'hwaddr' ])
ExportedFct('address_space_get_system_memory', 'AddressSpace *', [], priv = 'libqemu_address_space_get_system_memory')
ExportedFct('address_space_update_topology', 'void', [ 'AddressSpace *' ],
            priv = 'libqemu_address_space_update_topology')
ExportedFct('get_system_memory', 'MemoryRegion *', [], priv = 'libqemu_get_system_memory')

ExportedType('QemuMemoryListener', 'MemoryListener')
ExportedFct('memory_listener_new', 'MemoryListener *', [ 'void *', 'const char*' ],
            priv = 'libqemu_memory_listener_new')
ExportedFct('memory_listener_free', 'void', [ 'MemoryListener *' ],
            priv = 'libqemu_memory_listener_free')
ExportedFct('memory_listener_register', 'void', [ 'MemoryListener *', 'AddressSpace *' ])
ExportedFct('memory_listener_set_map_cb', 'void', ['MemoryListener *', 'LibQemuMlMapCb' ],
            priv='libqemu_memory_listener_set_map_cb')

PrivateInclude('hw/core/irq.h')
PublicInclude('libqemu/wrappers/gpio.h')
ExportedType('QemuGpio', 'struct IRQState')

ExportedFct('gpio_new', 'struct IRQState *', [ 'LibQemuGpioHandlerFn', 'void *' ],
        priv = 'libqemu_gpio_new')
ExportedFct('gpio_set', 'void', [ 'struct IRQState *', 'int'],
        priv = 'qemu_set_irq', iothread_locked = True)

PrivateInclude("hw/pci/pci_device.h")
PublicInclude("libqemu/wrappers/pcie.h")
ExportedType('QemuPCIDevice', 'PCIDevice')
ExportedFct('pcie_msi_notify', 'bool', ['PCIDevice*', 'unsigned'],
            priv='libqemu_pcie_msi_notify', iothread_locked=True)
ExportedFct('pcie_msix_notify', 'bool', ['PCIDevice*', 'unsigned'],
            priv='libqemu_pcie_msix_notify', iothread_locked=True)
ExportedFct('pcie_register_callbacks', 'bool', ['PCIDevice*', 'void*', 'const LibQemuPCIeCallbacks*'],
            priv='libqemu_pcie_register_callbacks', iothread_locked=True)
ExportedFct('pcie_clear_callbacks', 'bool', ['PCIDevice*', 'void*'],
            priv='libqemu_pcie_clear_callbacks', iothread_locked=True)
ExportedFct('pcie_callbacks_data', 'bool', ['PCIDevice*', 'LibQemuPCIeCbData*'],
            priv='libqemu_pcie_callbacks_data', iothread_locked=True)

PrivateInclude('hw/core/qdev.h')
PrivateInclude('hw/core/qdev-clock.h')
PrivateInclude('hw/core/qdev-properties.h')
ExportedType('QemuDevice', 'DeviceState')
ExportedType('QemuBus', 'BusState')

ExportedFct('qdev_get_child_bus', 'BusState *', [ 'DeviceState *', 'const char *' ])
ExportedFct('qdev_set_parent_bus', 'void', [ 'DeviceState *', 'BusState *' ])

ExportedFct('qdev_connect_gpio_out', 'void', [ 'DeviceState *', 'int', 'struct IRQState *' ])
ExportedFct('qdev_connect_gpio_out_named', 'void',
        [ 'DeviceState *', 'const char *', 'int', 'struct IRQState *' ])
ExportedFct('qdev_get_gpio_in', 'struct IRQState *', [ 'DeviceState *', 'int' ])
ExportedFct('qdev_get_gpio_in_named', 'struct IRQState *', [ 'DeviceState *', 'const char *', 'int' ])
ExportedFct('qdev_prop_set_chr', 'void', [ 'DeviceState *', 'const char *', 'Chardev *'])
ExportedFct('qdev_prop_set_string', 'void', [ 'DeviceState *', 'const char *', 'const char *' ]);

PrivateInclude('hw/core/clock.h')
ExportedType('QemuClock', 'Clock')

ExportedFct('clock_new', 'Clock *', [ 'Object *', 'const char *' ])
ExportedFct('clock_set_hz', 'bool', [ 'Clock *', 'unsigned' ])
ExportedFct('qdev_connect_clock_in', 'void', [ 'DeviceState *', 'const char *', 'Clock *' ])

PrivateInclude('libqemu/wrappers/qdev.h')
ExportedFct('qdev_prop_set_uint_array', 'void', [ 'DeviceState *', 'const char *', 'unsigned int *', 'int'],
            priv = 'libqemu_qdev_prop_set_uint_array')

ExportedFct('qdev_set_id', 'void', ['DeviceState *', 'const char *'],
            priv= 'libqemu_qdev_set_id')

PrivateInclude('hw/core/sysbus.h')
ExportedType('QemuSysBusDevice', 'SysBusDevice')

ExportedFct('sysbus_mmio_get_region', 'MemoryRegion *', [ 'SysBusDevice *', 'int' ])
ExportedFct('sysbus_connect_gpio_out', 'void', [ 'SysBusDevice *', 'int', 'struct IRQState *' ],
        priv = 'sysbus_connect_irq')

PrivateInclude('libqemu/wrappers/gpex.h')
ExportedFct('gpex_set_irq_num', 'int', [ 'SysBusDevice *', 'int', 'int' ],
            priv = 'libqemu_gpex_set_irq_num')

PublicInclude('libqemu/wrappers/display.h')
PrivateInclude('libqemu/wrappers/console.h')
PrivateInclude('ui/sdl2.h')
ExportedType('QemuConsole', 'Console')
ExportedType('DisplayGLCtxOps')
ExportedType('DisplayGLCtx')
ExportedType('DisplayChangeListenerOps', 'DclOps')
ExportedType('DisplayChangeListener', 'Dcl')
ExportedType('DisplayOptions')
ExportedType('DisplaySurface')
ExportedType('SDL_Window')
ExportedType('sdl2_console', 'SDL2Console')
ExportedType('QemuCursor')
ExportedFct('display_options_new', 'DisplayOptions *', [], priv = 'libqemu_display_options_new')
ExportedFct('display_gl_ctx_ops_new', 'DisplayGLCtxOps *', [ 'LibQemuIsCompatibleDclFn' ], priv = 'libqemu_display_gl_ctx_ops_new')
ExportedFct('console_lookup_by_index', 'QemuConsole *', [ 'int' ], priv = 'qemu_console_lookup_by_index')
ExportedFct('console_get_index', 'int', [ 'QemuConsole *' ], priv = 'qemu_console_get_index')
ExportedFct('console_is_graphic', 'bool', [ 'QemuConsole *' ], priv = 'qemu_console_is_graphic')
ExportedFct('console_set_display_gl_ctx', 'void', [ 'QemuConsole *', 'DisplayGLCtx *' ], priv = 'qemu_console_set_display_gl_ctx')
ExportedFct('console_set_window_id', 'void', [ 'QemuConsole *', 'int' ], priv = 'qemu_console_set_window_id')
ExportedFct('sdl2_create_consoles', 'void', [ 'int' ])
ExportedFct('sdl2_get_console', 'sdl2_console *', [ 'int' ])
ExportedFct('sdl_cleanup', 'void', [])
ExportedFct('sdl2_console_init', 'void',
            [ 'sdl2_console *', 'QemuConsole *', 'void *' ],
            priv = 'libqemu_sdl2_console_init')
ExportedFct('sdl2_console_set_hidden', 'void', [ 'sdl2_console *', 'bool' ], priv = 'libqemu_sdl2_console_set_hidden')
ExportedFct('sdl2_console_set_idx', 'void', [ 'sdl2_console *', 'int' ], priv = 'libqemu_sdl2_console_set_idx')
ExportedFct('sdl2_console_set_opts', 'void', [ 'sdl2_console *', 'DisplayOptions *' ], priv = 'libqemu_sdl2_console_set_opts')
ExportedFct('sdl2_console_set_opengl', 'void', [ 'sdl2_console *', 'bool' ], priv = 'libqemu_sdl2_console_set_opengl')
ExportedFct('sdl2_console_set_dcl_ops', 'void', [ 'sdl2_console *', 'DisplayChangeListenerOps*' ], priv = 'libqemu_sdl2_console_set_dcl_ops')
ExportedFct('sdl2_console_set_dgc_ops', 'void', [ 'sdl2_console *', 'DisplayGLCtxOps*' ], priv = 'libqemu_sdl2_console_set_dgc_ops')
ExportedFct('sdl2_console_get_real_window', 'SDL_Window *', [ 'sdl2_console *' ], priv = 'libqemu_sdl2_console_get_real_window')
ExportedFct('sdl2_console_get_dcl', 'DisplayChangeListener *', [ 'sdl2_console *' ], priv = 'libqemu_sdl2_console_get_dcl')
ExportedFct('sdl2_console_get_dgc', 'DisplayGLCtx *', [ 'sdl2_console *' ], priv = 'libqemu_sdl2_console_get_dgc')
ExportedFct('sdl2_console_set_window_id', 'void',
            [ 'sdl2_console *', 'QemuConsole *' ],
            priv = 'libqemu_sdl2_console_set_window_id')
ExportedFct('dcl_get_ops', 'const DisplayChangeListenerOps *', [ 'DisplayChangeListener *' ], priv = 'libqemu_dcl_get_ops')
ExportedFct('dcl_get_user_data', 'void *', [ 'DisplayChangeListener *' ], priv = 'libqemu_dcl_get_user_data')
ExportedFct('dcl_ops_new', 'DisplayChangeListenerOps *', [], priv = 'libqemu_dcl_ops_new')
ExportedFct('dcl_ops_set_name', 'void', [ 'DisplayChangeListenerOps *', 'const char *' ], priv = 'libqemu_dcl_ops_set_name')
ExportedFct('dcl_ops_set_gfx_update', 'void', [ 'DisplayChangeListenerOps *', 'LibQemuGfxUpdateFn' ], priv = 'libqemu_dcl_ops_set_gfx_update')
ExportedFct('dcl_ops_set_gfx_switch', 'void', [ 'DisplayChangeListenerOps *', 'LibQemuGfxSwitchFn' ], priv = 'libqemu_dcl_ops_set_gfx_switch')
ExportedFct('dcl_ops_set_refresh', 'void', [ 'DisplayChangeListenerOps *', 'LibQemuRefreshFn' ], priv = 'libqemu_dcl_ops_set_refresh')
ExportedFct('dcl_ops_set_window_create', 'void',
            [ 'DisplayChangeListenerOps *', 'LibQemuWindowCreateFn' ],
            priv = 'libqemu_dcl_ops_set_window_create')
ExportedFct('dcl_ops_set_window_destroy', 'void',
            [ 'DisplayChangeListenerOps *', 'LibQemuWindowDestroyFn' ],
            priv = 'libqemu_dcl_ops_set_window_destroy')
ExportedFct('dcl_ops_set_window_resize', 'void',
            [ 'DisplayChangeListenerOps *', 'LibQemuWindowResizeFn' ],
            priv = 'libqemu_dcl_ops_set_window_resize')
ExportedFct('dcl_ops_set_poll_events', 'void',
            [ 'DisplayChangeListenerOps *', 'LibQemuPollEventsFn' ],
            priv = 'libqemu_dcl_ops_set_poll_events')
ExportedFct('dcl_register', 'void', [ 'DisplayChangeListener *' ], priv = 'register_displaychangelistener')

ExportedFct('sdl2_init', 'int', [ 'void' ], priv = 'libqemu_sdl2_init')
ExportedFct('sdl2_get_error', 'const char *', [ 'void' ],
            priv = 'libqemu_sdl2_get_error')

ExportedFct('sdl2_2d_update', 'void', [ 'DisplayChangeListener *', 'int', 'int', 'int' , 'int' ])
ExportedFct('sdl2_2d_switch', 'void', [ 'DisplayChangeListener *', 'DisplaySurface *' ])
ExportedFct('sdl2_2d_refresh', 'void', [ 'DisplayChangeListener *' ])

ExportedFct('sdl2_gl_update', 'void', [ 'DisplayChangeListener *', 'int', 'int', 'int' , 'int' ])
ExportedFct('sdl2_gl_switch', 'void', [ 'DisplayChangeListener *', 'DisplaySurface *' ])
ExportedFct('sdl2_gl_refresh', 'void', [ 'DisplayChangeListener *' ])
ExportedFct('sdl2_window_create', 'void', [ 'DisplayChangeListener *' ])
ExportedFct('sdl2_window_destroy', 'void', [ 'DisplayChangeListener *' ])
ExportedFct('sdl2_window_resize', 'void', [ 'DisplayChangeListener *' ])
ExportedFct('sdl2_poll_events', 'void', [ 'DisplayChangeListener *' ])
ExportedFct('dcl_dpy_gfx_replace_surface', 'void', [ 'DisplayChangeListener *', 'DisplaySurface *' ])

ExportedFct('sdl2_gl_create_context', 'QEMUGLContext', [ 'DisplayGLCtx*', 'QEMUGLParams*' ])
ExportedFct('sdl2_gl_destroy_context', 'void', [ 'DisplayGLCtx*', 'QEMUGLContext' ])
ExportedFct('sdl2_gl_make_context_current', 'int', [ 'DisplayGLCtx*', 'QEMUGLContext' ])

PublicInclude('libqemu/wrappers/cpu.h')
PrivateInclude('accel/tcg/cpu-loop.h')
ExportedFct('cpu_loop', 'void', [ 'Object *' ], priv = 'libqemu_cpu_loop')
ExportedFct('cpu_loop_is_busy', 'bool', [ 'Object *' ], priv = 'libqemu_cpu_loop_is_busy')
ExportedFct('cpu_can_run', 'bool', [ 'Object *' ], priv = 'libqemu_cpu_can_run')
ExportedFct('cpu_register_thread', 'void', [ 'Object *' ], priv = 'libqemu_cpu_register_thread')
ExportedFct('cpu_kick', 'void', [ 'Object *' ], priv = 'qemu_cpu_kick')
ExportedFct('cpu_reset', 'void', [ 'Object *', 'bool' ],
        priv = 'libqemu_cpu_reset', on_iothread = True)
ExportedFct('cpu_halt', 'void', [ 'Object *', 'bool', ], priv = 'libqemu_cpu_halt')
ExportedFct('cpu_set_soft_stopped', 'void', [ 'Object *', 'bool' ],
        priv = 'libqemu_cpu_set_soft_stopped')
ExportedFct('cpu_get_soft_stopped', 'bool', [ 'Object *', ],
        priv = 'libqemu_cpu_get_soft_stopped')
ExportedFct('cpu_remove_sync', 'void', [ 'Object *' ])
ExportedFct('cpu_set_unplug', 'void', [ 'Object *', 'bool' ], priv = 'libqemu_cpu_set_unplug')
ExportedFct('current_cpu_get', 'Object *', [], priv = 'libqemu_current_cpu_get')
ExportedFct('current_cpu_set', 'void', [ 'Object *' ], priv = 'libqemu_current_cpu_set')
ExportedFct('async_run_on_cpu', 'void', [ 'Object *', 'LibQemuAsyncCpuJobFn', 'void *' ],
        priv = 'libqemu_async_run_on_cpu')
ExportedFct('async_safe_run_on_cpu', 'void', [ 'Object *', 'LibQemuAsyncCpuJobFn', 'void *' ],
        priv = 'libqemu_async_safe_run_on_cpu')
ExportedFct('cpu_restore_state', 'bool', [ 'Object *', 'uintptr_t'])
ExportedFct('cpu_loop_exit_noexc', 'void', [ 'Object *' ])
ExportedFct('cpu_in_exclusive_context', 'bool', [ 'const Object *'])
ExportedFct('cpu_get_index', 'int', [ 'const Object *' ], priv = 'libqemu_cpu_get_index')
ExportedFct('cpu_get_mem_io_pc', 'uintptr_t', [ 'Object *' ], priv = 'libqemu_cpu_get_mem_io_pc')
ExportedFct('cpu_set_vcpu_dirty', 'void', [ 'Object *', 'bool' ],
        priv = 'libqemu_cpu_set_vcpu_dirty')

PrivateInclude('libqemu/wrappers/gdbserver.h')
ExportedFct('gdbserver_start', 'void', ['const char *'], priv = 'libqemu_gdbserver_start', on_iothread = True)
ExportedFct('libqemu_set_autostart', 'void', ['int'])

PrivateInclude('system/runstate.h')
ExportedFct('vm_start', 'void', [])
ExportedFct('vm_stop_paused', 'void', [], priv = 'libqemu_vm_stop_paused')

PublicInclude('libqemu/wrappers/timer.h')
ExportedType('QemuTimer', 'QEMUTimer')
ExportedFct('clock_virtual_get_ns', 'int64_t', [ ], priv = 'libqemu_clock_virtual_get_ns')
ExportedFct('timer_new_virtual_ns', 'QemuTimer *', [ 'LibQemuTimerCb', 'void *' ],
        priv = 'libqemu_timer_new_virtual_ns')
ExportedFct('timer_free', 'void', [ 'QemuTimer *' ])
ExportedFct('timer_mod_ns', 'void', [ 'QemuTimer *', 'int64_t' ])
ExportedFct('timer_del', 'void', [ 'QemuTimer *' ])

PrivateInclude('system/ram_addr.h')
PrivateInclude('exec/translation-block.h')
ExportedFct('tb_invalidate_phys_range', 'void', [ 'uint64_t', 'uint64_t' ])

PrivateInclude('libqemu/wrappers/chardev.h')
ExportedType('QemuChardev', 'Chardev')
ExportedFct('char_dev_new', 'Chardev *', [ 'const char *', 'const char *' ],
        priv = 'libqemu_char_dev_new')

PublicInclude('libqemu/wrappers/libqemu.h')
ExportedFct('set_cpu_end_of_loop_cb', 'void', [ 'LibQemuCpuEndOfLoopFn', 'void *' ],
        priv = 'libqemu_set_cpu_end_of_loop_cb')
ExportedFct('set_cpu_kick_cb', 'void', [ 'LibQemuCpuKickFn', 'void *' ],
        priv = 'libqemu_set_cpu_kick_cb')
ExportedFct('set_iommu_translate_cb', 'void',
        [ 'LibQemuIOMMUTranslateFn', 'void *' ],
        priv = 'libqemu_set_iommu_translate_cb')

ExportedFct('enable_opengl', 'void', [], priv = 'libqemu_enable_opengl')

PrivateInclude('qemu/coroutine.h')
ExportedFct('coroutine_yield', 'void', [], priv = 'qemu_coroutine_yield')

PrivateInclude('system/system.h')
ExportedFct('finish_qemu_init', 'void', [ ], priv='finish_qemu_init', on_iothread = True)

ExportedFct('sysbus_get_default', 'BusState *', [ ])
# ARM specific exports (32-bit and 64-bit)
PrivateInclude('libqemu/wrappers/target/arm.h', arch = 'arm')
ExportedFct('cpu_arm_set_imp_buildoptr', 'void', [ 'Object *', 'uint32_t' ],
        priv = 'libqemu_cpu_arm_set_imp_buildoptr', arch = 'arm')
ExportedFct('cpu_arm_set_cpu_on_and_reset', 'int', [ 'Object *'],
        priv = 'libqemu_arm_set_cpu_on_and_reset', arch = 'arm')
ExportedFct('cpu_arm_set_cpu_off', 'int', [ 'Object *'],
        priv = 'libqemu_arm_set_cpu_off', arch = 'arm')


# TCG PLUGIN API exports
PublicInclude('plugins/qemu-plugin.h')
PrivateInclude('qemu/plugin.h')

ExportedFct('qemu_plugin_uninstall', 'void',
            ['qemu_plugin_id_t', 'qemu_plugin_simple_cb_t'])
ExportedFct('qemu_plugin_reset', 'void',
            ['qemu_plugin_id_t', 'qemu_plugin_simple_cb_t'])
ExportedFct('qemu_plugin_register_vcpu_init_cb', 'void',
            ['qemu_plugin_id_t', 'qemu_plugin_vcpu_simple_cb_t'])
ExportedFct('qemu_plugin_register_vcpu_exit_cb', 'void',
            ['qemu_plugin_id_t', 'qemu_plugin_vcpu_simple_cb_t'])
ExportedFct('qemu_plugin_register_vcpu_idle_cb', 'void',
            ['qemu_plugin_id_t', 'qemu_plugin_vcpu_simple_cb_t'])
ExportedFct('qemu_plugin_register_vcpu_resume_cb', 'void',
            ['qemu_plugin_id_t', 'qemu_plugin_vcpu_simple_cb_t'])
ExportedFct('qemu_plugin_register_vcpu_tb_trans_cb', 'void',
            ['qemu_plugin_id_t', 'qemu_plugin_vcpu_tb_trans_cb_t'])
ExportedFct('qemu_plugin_register_vcpu_tb_exec_cb', 'void',
            ['struct qemu_plugin_tb *', 'qemu_plugin_vcpu_udata_cb_t',
             'enum qemu_plugin_cb_flags', 'void *'])
ExportedFct('qemu_plugin_register_vcpu_tb_exec_cond_cb', 'void',
            ['struct qemu_plugin_tb *', 'qemu_plugin_vcpu_udata_cb_t',
             'enum qemu_plugin_cb_flags', 'enum qemu_plugin_cond',
             'qemu_plugin_u64', 'uint64_t', 'void *'])
ExportedFct('qemu_plugin_register_vcpu_tb_exec_inline_per_vcpu', 'void',
            ['struct qemu_plugin_tb *', 'enum qemu_plugin_op',
             'qemu_plugin_u64', 'uint64_t'])
ExportedFct('qemu_plugin_register_vcpu_insn_exec_cb', 'void',
            ['struct qemu_plugin_insn *', 'qemu_plugin_vcpu_udata_cb_t',
             'enum qemu_plugin_cb_flags', 'void *'])
ExportedFct('qemu_plugin_register_vcpu_insn_exec_cond_cb', 'void',
            ['struct qemu_plugin_insn *', 'qemu_plugin_vcpu_udata_cb_t',
             'enum qemu_plugin_cb_flags', 'enum qemu_plugin_cond',
             'qemu_plugin_u64', 'uint64_t', 'void *'])
ExportedFct('qemu_plugin_register_vcpu_insn_exec_inline_per_vcpu', 'void',
            ['struct qemu_plugin_insn *', 'enum qemu_plugin_op',
             'qemu_plugin_u64', 'uint64_t'])
ExportedFct('qemu_plugin_tb_n_insns', 'size_t',
            ['const struct qemu_plugin_tb *'])
ExportedFct('qemu_plugin_tb_vaddr', 'uint64_t',
            ['const struct qemu_plugin_tb *'])
ExportedFct('qemu_plugin_tb_get_insn', 'struct qemu_plugin_insn *',
            ['const struct qemu_plugin_tb *', 'size_t'])
ExportedFct('qemu_plugin_insn_data', 'size_t',
            ['const struct qemu_plugin_insn *', 'void *', 'size_t'])
ExportedFct('qemu_plugin_insn_size', 'size_t',
            ['const struct qemu_plugin_insn *'])
ExportedFct('qemu_plugin_insn_vaddr', 'uint64_t',
            ['const struct qemu_plugin_insn *'])
ExportedFct('qemu_plugin_insn_haddr', 'void *',
            ['const struct qemu_plugin_insn *'])
ExportedFct('qemu_plugin_mem_size_shift', 'unsigned int',
            ['qemu_plugin_meminfo_t'])
ExportedFct('qemu_plugin_mem_is_sign_extended', 'bool',
            ['qemu_plugin_meminfo_t'])
ExportedFct('qemu_plugin_mem_is_big_endian', 'bool',
            ['qemu_plugin_meminfo_t'])
ExportedFct('qemu_plugin_mem_is_store', 'bool',
            ['qemu_plugin_meminfo_t'])
ExportedFct('qemu_plugin_get_hwaddr', 'struct qemu_plugin_hwaddr *',
            ['qemu_plugin_meminfo_t', 'uint64_t'])
ExportedFct('qemu_plugin_hwaddr_is_io', 'bool',
            ['const struct qemu_plugin_hwaddr *'])
ExportedFct('qemu_plugin_hwaddr_phys_addr', 'uint64_t',
            ['const struct qemu_plugin_hwaddr *'])
ExportedFct('qemu_plugin_hwaddr_device_name', 'const char *',
            ['const struct qemu_plugin_hwaddr *'])
ExportedFct('qemu_plugin_register_vcpu_mem_cb', 'void',
            ['struct qemu_plugin_insn *', 'qemu_plugin_vcpu_mem_cb_t',
             'enum qemu_plugin_cb_flags', 'enum qemu_plugin_mem_rw', 'void *'])
ExportedFct('qemu_plugin_register_vcpu_mem_inline_per_vcpu', 'void',
            ['struct qemu_plugin_insn *', 'enum qemu_plugin_mem_rw',
             'enum qemu_plugin_op', 'qemu_plugin_u64', 'uint64_t'])
ExportedFct('qemu_plugin_request_time_control', 'const void *',
            ['qemu_plugin_id_t'])
ExportedFct('qemu_plugin_register_time_cb', 'void',
            ['const void *', 'qemu_plugin_time_cb_t', 'void *'])
ExportedFct('qemu_plugin_update_ns', 'void',
            ['const void *', 'int64_t'])
ExportedFct('qemu_plugin_register_vcpu_syscall_cb', 'void',
            ['qemu_plugin_id_t', 'qemu_plugin_vcpu_syscall_cb_t'])
ExportedFct('qemu_plugin_register_vcpu_syscall_ret_cb', 'void',
            ['qemu_plugin_id_t', 'qemu_plugin_vcpu_syscall_ret_cb_t'])
ExportedFct('qemu_plugin_insn_disas', 'char *',
            ['const struct qemu_plugin_insn *'])
ExportedFct('qemu_plugin_insn_symbol', 'const char *',
            ['const struct qemu_plugin_insn *'])
ExportedFct('qemu_plugin_vcpu_for_each', 'void',
            ['qemu_plugin_id_t', 'qemu_plugin_vcpu_simple_cb_t'])
ExportedFct('qemu_plugin_register_flush_cb', 'void',
            ['qemu_plugin_id_t', 'qemu_plugin_simple_cb_t'])
ExportedFct('qemu_plugin_register_atexit_cb', 'void',
            ['qemu_plugin_id_t', 'qemu_plugin_udata_cb_t', 'void *'])
ExportedFct('qemu_plugin_num_vcpus', 'int', [])
ExportedFct('qemu_plugin_cpu_request_pause', 'void', ['unsigned int'])
ExportedFct('qemu_plugin_cpu_resume', 'void', ['unsigned int'])
ExportedFct('qemu_plugin_bql_lock', 'void', [])
ExportedFct('qemu_plugin_bql_unlock', 'void', [])
ExportedFct('qemu_plugin_outs', 'void', ['const char *'])
ExportedFct('qemu_plugin_bool_parse', 'bool',
            ['const char *', 'const char *', 'bool *'])
ExportedFct('qemu_plugin_path_to_binary', 'const char *', [])
ExportedFct('qemu_plugin_start_code', 'uint64_t', [])
ExportedFct('qemu_plugin_end_code', 'uint64_t', [])
ExportedFct('qemu_plugin_entry_code', 'uint64_t', [])
ExportedFct('qemu_plugin_get_registers', 'GArray *', [])
ExportedFct('qemu_plugin_read_register', 'bool',
            ['struct qemu_plugin_register *', 'GByteArray *'])
ExportedFct('qemu_plugin_scoreboard_new', 'struct qemu_plugin_scoreboard *',
            ['size_t'])
ExportedFct('qemu_plugin_scoreboard_free', 'void',
            ['struct qemu_plugin_scoreboard *'])
ExportedFct('qemu_plugin_scoreboard_find', 'void *',
            ['struct qemu_plugin_scoreboard *', 'unsigned int'])
ExportedFct('qemu_plugin_u64_add', 'void',
            ['qemu_plugin_u64', 'unsigned int', 'uint64_t'])
ExportedFct('qemu_plugin_u64_get', 'uint64_t',
            ['qemu_plugin_u64', 'unsigned int'])
ExportedFct('qemu_plugin_u64_set', 'void',
            ['qemu_plugin_u64', 'unsigned int', 'uint64_t'])
ExportedFct('qemu_plugin_u64_sum', 'uint64_t',
            ['qemu_plugin_u64'])

# AArch64 specific exports
ExportedFct('cpu_arm_set_cp15_cbar', 'void', [ 'Object *', 'uint64_t' ],
        priv = 'libqemu_cpu_arm_set_cp15_cbar', arch = 'aarch64')
ExportedFct('cpu_arm_add_nvic_link', 'void', [ 'Object *' ],
        priv = 'libqemu_cpu_arm_add_nvic_link', arch = 'aarch64')
ExportedFct('arm_nvic_add_cpu_link', 'void', [ 'Object *' ],
        priv = 'libqemu_arm_nvic_add_cpu_link', arch = 'aarch64')
ExportedFct('cpu_aarch64_set_aarch64_mode', 'void', [ 'Object *', 'bool' ],
        priv = 'libqemu_cpu_aarch64_set_aarch64_mode', arch = 'aarch64')
ExportedFct('cpu_arm_get_exclusive_addr', 'uint64_t', [ 'const Object *' ],
        priv = 'libqemu_cpu_arm_get_exclusive_addr', arch = 'aarch64')
ExportedFct('cpu_arm_get_exclusive_val', 'uint64_t', [ 'const Object *' ],
        priv = 'libqemu_cpu_arm_get_exclusive_val', arch = 'aarch64')
ExportedFct('cpu_arm_set_exclusive_val', 'void', [ 'Object *', 'uint64_t' ],
        priv = 'libqemu_cpu_arm_set_exclusive_val', arch = 'aarch64')
ExportedFct('cpu_arm_post_init', 'void', [ 'Object *' ],
        priv = 'libqemu_cpu_arm_post_init', arch = 'aarch64')
ExportedFct('cpu_arm_register_reset', 'void', [ 'Object *' ],
        priv = 'libqemu_cpu_arm_register_reset', arch = 'aarch64')

# RISC-V specific exports
PublicInclude('libqemu/wrappers/target/riscv.h')
ExportedFct('cpu_riscv_register_mip_update_callback', 'void',
        [ 'LibQemuRiscvMipUpdateCallbackFn', 'void *' ],
        priv = 'libqemu_cpu_riscv_register_mip_update_callback', arch = 'riscv')
# hw/nvram/fw_cfg specific exports
PrivateInclude('hw/nvram/fw_cfg.h')
ExportedType('FWCfgState', 'FWCfgState')
ExportedFct('fw_cfg_add_i16', 'void', ['FWCfgState *', 'uint16_t', 'uint16_t'])
ExportedFct(
    'fw_cfg_add_file', 'void', ['FWCfgState *', 'const char *', 'void *', 'uint32_t']
)
ExportedFct(
    'fw_cfg_modify_file', 'void *', ['FWCfgState *', 'const char *', 'void *', 'uint32_t']
)
ExportedFct('fw_cfg_find', 'FWCfgState *', [])
ExportedFct('fw_cfg_set_dma_as', 'void', ['FWCfgState *', 'AddressSpace *'])

ExportedFct('set_iommu_attrs_to_index_cb', 'void',
        [ 'LibQemuIOMMUAttrsToIndexFn', 'void *' ],
        priv = 'libqemu_set_iommu_attrs_to_index_cb')
ExportedFct('set_iommu_num_indexes_cb', 'void',
        [ 'LibQemuIOMMUNumIndexesFn', 'void *' ],
        priv = 'libqemu_set_iommu_num_indexes_cb')
