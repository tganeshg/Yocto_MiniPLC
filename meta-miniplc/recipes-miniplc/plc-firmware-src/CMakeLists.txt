cmake_minimum_required(VERSION 3.16)
project(plc_firmware C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(JSONC REQUIRED json-c)
pkg_check_modules(MDCU_POOL REQUIRED mdcu-pool)

pkg_check_modules(CIVETWEB civetweb)
if(NOT CIVETWEB_FOUND)
    find_library(CIVETWEB_LIBRARIES NAMES civetweb REQUIRED)
    find_path(CIVETWEB_INCLUDE_DIRS NAMES civetweb.h REQUIRED PATH_SUFFIXES civetweb)
endif()

add_executable(plc_firmware
    plc_main.c
    api/rest_api.c
    api/rest_tags.c
    api/rest_plc.c
    api/rest_net.c
    api/rest_health.c
    api/rest_mqtt.c
    api/rest_about.c
    api/rest_netcfg.c
    api/rest_screens.c
    flexidon_about.c
    flexidon_net.c
    mqtt_config.c
    screens_config.c
    plc_shm.c
    config/device_config.c
    core/ntp_watch.c
    core/tag_registry.c
    modbus_config.c
)

target_include_directories(plc_firmware PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CIVETWEB_INCLUDE_DIRS}
    ${JSONC_INCLUDE_DIRS}
    ${MDCU_POOL_INCLUDE_DIRS}
)

target_compile_options(plc_firmware PRIVATE -Wall -Wextra)

target_link_libraries(plc_firmware PRIVATE
    ${CIVETWEB_LIBRARIES}
    ${JSONC_LIBRARIES}
    ${MDCU_POOL_LIBRARIES}
    Threads::Threads
    m
    rt
)

target_link_directories(plc_firmware PRIVATE
    ${MDCU_POOL_LIBRARY_DIRS}
)

# flexidon-net: applies the network settings (net-common), run by the firmware and the HMI
add_executable(flexidon-net flexidon_net_cli.c flexidon_net.c)
target_include_directories(flexidon-net PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${JSONC_INCLUDE_DIRS})
target_compile_options(flexidon-net PRIVATE -Wall -Wextra)
target_link_libraries(flexidon-net PRIVATE ${JSONC_LIBRARIES})

include(GNUInstallDirs)
install(TARGETS plc_firmware flexidon-net RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
