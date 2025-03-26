include(ExternalProject)

find_package(Python COMPONENTS Interpreter REQUIRED)

set(QEMU_CONF_ARGS
    -Dlibqemu=true
    -Db_staticpic=true
    --disable-debug-tcg
    --disable-sparse
    --enable-sdl
    --enable-vnc
    --enable-vnc-jpeg
    --disable-vnc-sasl
    --disable-xen
    --disable-brlapi
    --disable-png
    --disable-curses
    --disable-curl
    --disable-user
    --disable-linux-user
    --disable-bsd-user
    --enable-pie
    --disable-linux-aio
    --disable-attr
    --disable-install-blobs
    --disable-docs
    --disable-vhost-net
    --disable-spice
    --disable-usb-redir
    --disable-guest-agent
    --disable-cap-ng
    --disable-libiscsi
    --disable-libusb
    --disable-tools
    --disable-nettle
    --disable-virglrenderer
    --disable-virclrenderer
    --disable-virqnnrenderer
    --enable-opengl
    --enable-slirp
    --disable-vde
    --disable-vte
    --disable-rbd
    --disable-smartcard
    --disable-libnfs
    --disable-snappy
    --disable-numa
    --audio-drv-list=
    --disable-werror
    --disable-capstone
    --enable-kvm
    --enable-vhost-user
)

if (GS_ENABLE_VIRCLRENDERER)
    set(QEMU_CONF_ARGS ${QEMU_CONF_ARGS} --enable-virclrenderer)
    list(APPEND QEMU_DEPENDENCIES virclrenderer)
endif()

if (GS_ENABLE_VIRQNNRENDERER)
    message(STATUS "libqemu: enabling virqnnrender")
    set(QEMU_CONF_ARGS ${QEMU_CONF_ARGS} --enable-virqnnrenderer)
    list(APPEND QEMU_DEPENDENCIES virqnnrenderer qnn_sdk_path)
endif()

if (GS_ENABLE_VIRGLRENDERER)
    message(STATUS "libqemu: enabling virglrender")
    set(QEMU_CONF_ARGS ${QEMU_CONF_ARGS} --enable-virglrenderer)
endif()

# may be un-necissary in future releases of QEMU?
if (APPLE)
    set(QEMU_CONF_ARGS ${QEMU_CONF_ARGS}
        --enable-hvf
        --disable-strip
        --disable-pie
        --disable-gtk
        --disable-sdl-image
        --disable-kvm)
endif()

if (GS_ENABLE_CAPSTONE)
    message(STATUS "libqemu: enabling capstone dependency")
    set(QEMU_CONF_ARGS ${QEMU_CONF_ARGS} --enable-capstone)
endif()
set(QEMU_CONF_ARGS ${QEMU_CONF_ARGS} --cc=${CMAKE_C_COMPILER})
set(QEMU_CONF_ARGS ${QEMU_CONF_ARGS} --cxx=${CMAKE_CXX_COMPILER})
# QEMU compiles some helper programs to run at building time. Set this to
# your host compiler if you are cross-compiling libqemu to another platform.
if(LIBQEMU_HOST_CC)
    set(QEMU_CONF_ARGS ${QEMU_CONF_ARGS} --host-cc=${LIBQEMU_HOST_CC})
endif()

if (GS_ENABLE_SANITIZERS)
    set(QEMU_CONF_ARGS ${QEMU_CONF_ARGS} --enable-asan --enable-ubsan)
endif()

if (GS_ENABLE_LLD)
    set(QEMU_CONF_ARGS ${QEMU_CONF_ARGS} --extra-ldflags=-fuse-ld=lld)
endif()

if (GS_ENABLE_LTO)
    set(QEMU_CONF_ARGS ${QEMU_CONF_ARGS} --enable-lto)
endif()

if(GS_ENABLE_TSAN)
    set(QEMU_CONF_ARGS ${QEMU_CONF_ARGS} --enable-tsan)
endif()

if(QEMU_ENABLE_USB_REDIRECT)
    set(QEMU_CONF_ARGS ${QEMU_CONF_ARGS}
        --enable-usb-redir
        --enable-libusb
     )
endif()

string(TOUPPER "${CMAKE_BUILD_TYPE}" CMAKE_BUILD_TYPE)
message(STATUS "Build type : ${CMAKE_BUILD_TYPE}")
if(CMAKE_BUILD_TYPE STREQUAL "DEBUG")
    set(QEMU_CONF_ARGS ${QEMU_CONF_ARGS} --enable-debug --enable-debug-tcg --enable-debug-info)
elseif(CMAKE_BUILD_TYPE STREQUAL "RELWITHDEBINFO")
    set(QEMU_CONF_ARGS ${QEMU_CONF_ARGS} --enable-debug-info)
endif()

set(cflags "${CMAKE_C_FLAGS} ${CMAKE_C_FLAGS_${CMAKE_BUILD_TYPE}}")
set(cxxflags "${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${CMAKE_BUILD_TYPE}}")
set(ldflags "${CMAKE_EXE_LINKER_FLAGS} ${CMAKE_EXE_LINKER_FLAGS_${CMAKE_BUILD_TYPE}}")

# QEMU refuses to build with NDEBUG defined (it relies on assert() being
# active), but CMake's Release/MinSizeRel flags carry -DNDEBUG.
foreach(flags_var cflags cxxflags)
    string(REPLACE "-DNDEBUG" "" ${flags_var} "${${flags_var}}")
endforeach()

if(${CMAKE_CXX_STANDARD})
    set(cxxflags "-std=c++${CMAKE_CXX_STANDARD} ${cxxflags}")
endif()

# With cmake 3.12 we could use the list(TRANSFORM ...) operator
function(list_prefix_suffix var prefix suffix)
    set(tmp)
    foreach(item ${${var}})
        list(APPEND tmp ${prefix}${item}${suffix})
    endforeach()
    set(var ${tmp} PARENT_SCOPE)
endfunction()

set(target_list "")
foreach(target ${LIBQEMU_TARGETS})
    if(target_list)
        set(target_list "${target_list},${target}-softmmu")
    else()
        set(target_list "${target}-softmmu")
    endif()
endforeach()

# QEMU's own build parallelizes via meson/ninja. When the top-level project is
# built with GNU Make, a literal $(MAKE) in the recipe makes Make treat this as
# a recursive sub-make and forward its jobserver, so QEMU honours the user's -j.
if(CMAKE_GENERATOR MATCHES "Make")
    set(_qemu_build_command "$(MAKE)")
else()
    set(_qemu_build_command ${CMAKE_MAKE_PROGRAM})
endif()

ExternalProject_Add(qemu
    SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}
    CONFIGURE_COMMAND ${CONFIGURE_ENVIRONMENT_VARIABLE} ${CMAKE_CURRENT_SOURCE_DIR}/configure
        '--extra-ldflags=${ldflags}'
        '--extra-cflags=${cflags}'
        '--extra-cxxflags=${cxxflags}'
        --prefix=<INSTALL_DIR>
        --target-list=${target_list}
        ${QEMU_CONF_ARGS}
    BUILD_COMMAND ${_qemu_build_command}
    INSTALL_COMMAND ${CMAKE_MAKE_PROGRAM} install
    BUILD_ALWAYS on
)

ExternalProject_Get_Property(qemu INSTALL_DIR)
set(QEMU_INSTALL_DIR ${INSTALL_DIR})

install(DIRECTORY ${QEMU_INSTALL_DIR}/${LIBQEMU_INCLUDE_DIR} DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(DIRECTORY ${QEMU_INSTALL_DIR}/share/ DESTINATION ${CMAKE_INSTALL_DATAROOTDIR})

if(WIN32)
    set(LIBEXE "C:/Program Files (x86)/Microsoft Visual Studio/2019/Community/VC/Tools/MSVC/14.23.28105/bin/Hostx64/x64/lib.exe")
    foreach(target ${LIBQEMU_TARGETS})
        install(FILES ${CMAKE_CURRENT_BINARY_DIR}/qemu-prefix/src/qemu-build/${target}-softmmu/libqemu-system-${target}.dll DESTINATION lib)
        set(DEF "${CMAKE_CURRENT_BINARY_DIR}/qemu-prefix/src/qemu-build/${target}-softmmu/libqemu-system-${target}.def")
        install(CODE "execute_process(COMMAND \"${LIBEXE}\" /machine:x64 /NOLOGO /def:${DEF})")
        install(FILES ${CMAKE_CURRENT_BINARY_DIR}/libqemu-system-${target}.lib DESTINATION lib)
        install(CODE "execute_process(
            COMMAND ldd ${CMAKE_CURRENT_BINARY_DIR}/qemu-prefix/src/qemu-build/${target}-softmmu/libqemu-system-${target}.dll
            COMMAND grep \"/mingw64\"
            COMMAND cut -d' ' -f 3
            COMMAND xargs -n1 -IDLL cp -v DLL ${CMAKE_INSTALL_PREFIX}/lib
        )")
    endforeach()
else()
    foreach(target ${LIBQEMU_TARGETS})
        add_library(libqemu-${target} INTERFACE)

        if(APPLE)
            set(lib_name libqemu-system-${target}.dylib)
        else()
            set(lib_name libqemu-system-${target}.so)
        endif()
        set(lib_path ${QEMU_INSTALL_DIR}/lib/${lib_name})

        target_link_libraries(libqemu-${target} INTERFACE ${lib_name})

        install(FILES ${lib_path} DESTINATION ${LIBQEMU_LIB_DIR})
        install(TARGETS libqemu-${target} DESTINATION ${LIBQEMU_LIB_DIR} EXPORT libqemu-targets)
    endforeach()
endif()
