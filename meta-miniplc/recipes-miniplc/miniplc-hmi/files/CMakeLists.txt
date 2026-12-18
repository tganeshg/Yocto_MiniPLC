cmake_minimum_required(VERSION 3.16)
project(miniplc-hmi C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(LVGL REQUIRED lvgl)

# libdrm — needed because main.c calls lv_linux_drm_*().  lvgl.h transitively
# pulls xf86drmMode.h (which includes <drm.h>) via lv_conf.h LV_USE_LINUX_DRM=1
# and the DRM driver actually uses libdrm symbols at link time.
pkg_check_modules(DRM REQUIRED libdrm)

# Unified register pool — single source of truth shared with plc-firmware,
# protocol pollers, REST API, and the future ladder VM.
pkg_check_modules(MDCU_POOL REQUIRED mdcu-pool)

# json-c — the Modbus and DLMS views read their JSON config (written by the
# firmware REST server) from disk.
pkg_check_modules(JSONC REQUIRED json-c)

# Modbus and DLMS/COSEM are polled by separate processes (modbus-poller and
# dlms-poller; the latter owns the Gurux/GPL link). The HMI only shows them:
# *_view reads the config file + the register pool, *_config.c is the shared
# JSON parser. plc_view reads the PLC's tags and the applied project; plc_ctl sends
# run, stop and reset to plc-runtime.
add_executable(miniplc-hmi
    main.c
    menu.c
    modbus_view.c
    modbus_config.c
    dlms_view.c
    plc_view.c
    plc_ctl.c
    dlms_config.c
    mqtt_view.c
    mqtt_config.c
    flexidon_logo.c
    flexidon_about.c
    flexidon_net.c
    net_view.c
    screens_view.c
    screens_config.c
)

target_include_directories(miniplc-hmi PRIVATE
    ${LVGL_INCLUDE_DIRS}
    ${DRM_INCLUDE_DIRS}
    ${MDCU_POOL_INCLUDE_DIRS}
    ${JSONC_INCLUDE_DIRS}
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_compile_options(miniplc-hmi PRIVATE
    -Wall
    ${LVGL_CFLAGS_OTHER}
)

# LVGL ships several static libs in this build (liblvgl, liblvgl_demos,
# liblvgl_examples, liblvgl_thorvg).  pkg-config only lists liblvgl, so add
# the rest by hand — main.c includes lv_demos.h which has weak refs and at
# the Makefile level we linked all four to keep the symbol table closed.
target_link_libraries(miniplc-hmi PRIVATE
    lvgl_demos
    lvgl_examples
    lvgl_thorvg
    ${LVGL_LIBRARIES}
    ${DRM_LIBRARIES}
    ${MDCU_POOL_LIBRARIES}
    ${JSONC_LIBRARIES}
    m
    pthread
    rt
)

target_link_directories(miniplc-hmi PRIVATE
    ${LVGL_LIBRARY_DIRS}
    ${DRM_LIBRARY_DIRS}
    ${MDCU_POOL_LIBRARY_DIRS}
    ${JSONC_LIBRARY_DIRS}
)

include(GNUInstallDirs)
install(TARGETS miniplc-hmi RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
