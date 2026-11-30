cmake_minimum_required(VERSION 3.16)
project(plc-runtime C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(MDCU_POOL REQUIRED mdcu-pool)
pkg_check_modules(JSONC REQUIRED json-c)
pkg_check_modules(GPIOD REQUIRED libgpiod)

add_compile_options(-Wall -Wextra)
include_directories(${MDCU_POOL_INCLUDE_DIRS} ${JSONC_INCLUDE_DIRS} ${GPIOD_INCLUDE_DIRS})
link_directories(${MDCU_POOL_LIBRARY_DIRS} ${JSONC_LIBRARY_DIRS} ${GPIOD_LIBRARY_DIRS})

add_executable(plc-runtime plc_runtime_main.c plc_scan.c plc_exchange.c plc_control.c
    plc_io_gpiod.c plc_shm.c plc_exec.c plc_image.c plc_vm.c)
target_link_libraries(plc-runtime ${MDCU_POOL_LIBRARIES} ${JSONC_LIBRARIES} ${GPIOD_LIBRARIES} m pthread rt)

add_executable(plc-compiler plc_compiler_main.c plc_compile.c plc_sim.c plc_exec.c plc_image.c plc_vm.c)
target_link_libraries(plc-compiler ${JSONC_LIBRARIES} m)

include(GNUInstallDirs)
install(TARGETS plc-runtime plc-compiler RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
