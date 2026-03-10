cmake_minimum_required(VERSION 3.20)

if (NOT DEFINED CMAKE_TOOLCHAIN_FILE AND DEFINED ENV{VCPKG_ROOT})
    set(CMAKE_TOOLCHAIN_FILE
            "$ENV{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake"
            CACHE STRING "Vcpkg toolchain file")
endif ()

project(ems LANGUAGES C CXX)

include(FetchContent)

FetchContent_Declare(
        spdlog
        GIT_REPOSITORY https://github.com/gabime/spdlog.git
        GIT_TAG v1.12.0
)
FetchContent_MakeAvailable(spdlog)

find_package(PahoMqttCpp CONFIG REQUIRED)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_LIST_DIR}/cmake")

set(LIBMODBUS_SRC_DIR "${CMAKE_CURRENT_LIST_DIR}/third_party/libmodbus/src")
set(LIBMODBUS_WIN32_DIR "${LIBMODBUS_SRC_DIR}/win32")
set(LIBMODBUS_BUILD_DIR "${CMAKE_CURRENT_BINARY_DIR}/libmodbus")

set(LIBMODBUS_VERSION_MAJOR 3)
set(LIBMODBUS_VERSION_MINOR 1)
set(LIBMODBUS_VERSION_MICRO 12)
set(LIBMODBUS_VERSION
        "${LIBMODBUS_VERSION_MAJOR}.${LIBMODBUS_VERSION_MINOR}.${LIBMODBUS_VERSION_MICRO}")

file(MAKE_DIRECTORY "${LIBMODBUS_BUILD_DIR}")
configure_file(
        "${LIBMODBUS_SRC_DIR}/modbus-version.h.in"
        "${LIBMODBUS_BUILD_DIR}/modbus-version.h"
        @ONLY
)
configure_file(
        "${LIBMODBUS_WIN32_DIR}/config.h.win32"
        "${LIBMODBUS_BUILD_DIR}/config.h"
        @ONLY
)

add_library(libmodbus STATIC
        "${LIBMODBUS_SRC_DIR}/modbus.c"
        "${LIBMODBUS_SRC_DIR}/modbus-data.c"
        "${LIBMODBUS_SRC_DIR}/modbus-rtu.c"
        "${LIBMODBUS_SRC_DIR}/modbus-tcp.c"
)

target_include_directories(libmodbus PUBLIC
        "${LIBMODBUS_SRC_DIR}"
        "${LIBMODBUS_BUILD_DIR}"
)
if (WIN32)
    target_link_libraries(libmodbus PUBLIC ws2_32)
endif ()

add_library(modbus_protocol
        src/modbus/transport/channel.cpp
        src/modbus/transport/rtu_channel.cpp
        src/modbus/transport/tcp_channel.cpp
        src/modbus/protocol/parser.cpp
        src/modbus/protocol/rtu_parser.cpp
        src/modbus/protocol/tcp_parser.cpp
        src/modbus/execute/execute.cpp
        src/modbus/execute/rtu_execute.cpp
        src/modbus/execute/tcp_execute.cpp
        src/launch/config_watcher.cpp
        src/launch/task_manager.cpp
        src/task/modbus.cpp
        src/logging/logging.cpp
        include/task/modbus.h
        include/modbus/execute/execute.h
        include/modbus/execute/rtu.h
        include/modbus/execute/tcp.h
        include/launch/config_watcher.h
        include/logging/logging.h
        include/launch/task_manager.h
)

target_include_directories(modbus_protocol PUBLIC include)
target_link_libraries(modbus_protocol PUBLIC libmodbus spdlog::spdlog_header_only)

add_executable(ems
        main.cpp
        include/modbus/point/point.h
        include/launch/config_watcher.h
        src/link/mqtt/client.cpp
)

target_link_libraries(ems PRIVATE modbus_protocol)
target_link_libraries(ems PRIVATE PahoMqttCpp::paho-mqttpp3)
