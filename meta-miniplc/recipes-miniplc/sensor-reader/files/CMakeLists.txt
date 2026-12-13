cmake_minimum_required(VERSION 3.16)
project(sensor-reader C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(MDCU_POOL REQUIRED mdcu-pool)

add_executable(sensor-reader
    sensor_reader_main.c
    driver_main.c
)

target_include_directories(sensor-reader PRIVATE
    ${MDCU_POOL_INCLUDE_DIRS}
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_compile_options(sensor-reader PRIVATE -Wall -Wextra -Werror)

target_link_libraries(sensor-reader PRIVATE ${MDCU_POOL_LIBRARIES} pthread rt)
target_link_directories(sensor-reader PRIVATE ${MDCU_POOL_LIBRARY_DIRS})

include(GNUInstallDirs)
install(TARGETS sensor-reader RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
