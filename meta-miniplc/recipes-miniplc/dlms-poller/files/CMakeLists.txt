cmake_minimum_required(VERSION 3.16)
project(dlms-poller C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)

# Shared register pool (values + status) and json-c (config parsing).
pkg_check_modules(MDCU_POOL REQUIRED mdcu-pool)
pkg_check_modules(JSONC REQUIRED json-c)

# Gurux.DLMS.c — GPL-2.0-only (dual-licensed). This is the only binary that
# links it; see meta-miniplc/PLAN.md. Its pkg-config Cflags carry
# -DDLMS_IGNORE_SERVER, which must match the library build.
pkg_check_modules(GURUX REQUIRED gurux-dlms)

add_executable(dlms-poller
    dlms_poller_main.c
    driver_main.c
    dlms_master.c
    dlms_config.c
    dlms_gurux_bridge.c
)

target_include_directories(dlms-poller PRIVATE
    ${MDCU_POOL_INCLUDE_DIRS}
    ${JSONC_INCLUDE_DIRS}
    ${GURUX_INCLUDE_DIRS}
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_compile_options(dlms-poller PRIVATE -Wall ${GURUX_CFLAGS_OTHER})

target_link_libraries(dlms-poller PRIVATE
    ${MDCU_POOL_LIBRARIES}
    ${JSONC_LIBRARIES}
    ${GURUX_LIBRARIES}
    m pthread rt
)

target_link_directories(dlms-poller PRIVATE
    ${MDCU_POOL_LIBRARY_DIRS}
    ${JSONC_LIBRARY_DIRS}
    ${GURUX_LIBRARY_DIRS}
)

include(GNUInstallDirs)
install(TARGETS dlms-poller RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
