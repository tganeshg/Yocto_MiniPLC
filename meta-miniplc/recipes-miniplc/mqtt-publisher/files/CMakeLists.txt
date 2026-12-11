cmake_minimum_required(VERSION 3.16)
project(mqtt-publisher C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)

pkg_check_modules(MDCU_POOL REQUIRED mdcu-pool)
pkg_check_modules(JSONC REQUIRED json-c)
# libmosquitto (EPL-2.0 / EDL-1.0). This is the only binary that links it,
# like libmodbus in modbus-poller and Gurux in dlms-poller.
pkg_check_modules(MOSQ REQUIRED libmosquitto)
# OpenSSL only to read why a TLS check failed (the session libmosquitto opened).
pkg_check_modules(SSL REQUIRED libssl libcrypto)

add_executable(mqtt-publisher
    mqtt_publisher_main.c
    mqtt_link.c
    spb_encode.c
    spb_node.c
    mqtt_queue.c
    mqtt_source.c
    mqtt_config.c
    mqtt_rules.c
    driver_main.c
)

target_include_directories(mqtt-publisher PRIVATE
    ${MDCU_POOL_INCLUDE_DIRS}
    ${JSONC_INCLUDE_DIRS}
    ${MOSQ_INCLUDE_DIRS}
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_compile_options(mqtt-publisher PRIVATE -Wall -Wextra)
target_link_directories(mqtt-publisher PRIVATE ${MDCU_POOL_LIBRARY_DIRS} ${JSONC_LIBRARY_DIRS} ${MOSQ_LIBRARY_DIRS} ${SSL_LIBRARY_DIRS})
target_link_libraries(mqtt-publisher PRIVATE
    ${MDCU_POOL_LIBRARIES} ${JSONC_LIBRARIES} ${MOSQ_LIBRARIES} ${SSL_LIBRARIES} Threads::Threads m rt)

include(GNUInstallDirs)
install(TARGETS mqtt-publisher RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
