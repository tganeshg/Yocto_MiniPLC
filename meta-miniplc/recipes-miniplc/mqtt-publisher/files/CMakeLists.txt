cmake_minimum_required(VERSION 3.16)
project(mqtt-publisher C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)

# libmosquitto (EPL-2.0 / EDL-1.0). This is the only binary that links it,
# like libmodbus in modbus-poller and Gurux in dlms-poller.
pkg_check_modules(MOSQ REQUIRED libmosquitto)

add_executable(mqtt-publisher
    mqtt_publisher_main.c
)

target_include_directories(mqtt-publisher PRIVATE
    ${MOSQ_INCLUDE_DIRS}
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_compile_options(mqtt-publisher PRIVATE -Wall -Wextra)
target_link_directories(mqtt-publisher PRIVATE ${MOSQ_LIBRARY_DIRS})
target_link_libraries(mqtt-publisher PRIVATE ${MOSQ_LIBRARIES})

include(GNUInstallDirs)
install(TARGETS mqtt-publisher RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
