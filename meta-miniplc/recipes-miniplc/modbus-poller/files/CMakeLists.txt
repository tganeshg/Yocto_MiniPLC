cmake_minimum_required(VERSION 3.16)
project(modbus-poller C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(MDCU_POOL REQUIRED mdcu-pool)
pkg_check_modules(JSONC REQUIRED json-c)
pkg_check_modules(MODBUS REQUIRED libmodbus)

add_executable(modbus-poller
    modbus_poller_main.c
    driver_main.c
    modbus_master.c
    modbus_config.c
    libmodbus_bridge.c
)

target_include_directories(modbus-poller PRIVATE
    ${MDCU_POOL_INCLUDE_DIRS}
    ${JSONC_INCLUDE_DIRS}
    ${MODBUS_INCLUDE_DIRS}
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_compile_options(modbus-poller PRIVATE -Wall -Wextra)

target_link_libraries(modbus-poller PRIVATE
    ${MDCU_POOL_LIBRARIES}
    ${JSONC_LIBRARIES}
    ${MODBUS_LIBRARIES}
    m pthread rt
)

target_link_directories(modbus-poller PRIVATE
    ${MDCU_POOL_LIBRARY_DIRS}
    ${JSONC_LIBRARY_DIRS}
    ${MODBUS_LIBRARY_DIRS}
)

include(GNUInstallDirs)
install(TARGETS modbus-poller RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
