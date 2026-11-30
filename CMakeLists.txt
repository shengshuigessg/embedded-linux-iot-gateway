cmake_minimum_required(VERSION 3.16)

project(embedded_linux_iot_gateway VERSION 0.1.0 LANGUAGES CXX)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "The gateway requires Linux APIs. On Windows, build inside WSL.")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)
find_package(SQLite3 REQUIRED)
find_package(nlohmann_json 3.2 QUIET)

option(GATEWAY_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

add_library(gateway_build_options INTERFACE)
target_compile_options(gateway_build_options INTERFACE -Wall -Wextra -Wpedantic)
if(GATEWAY_SANITIZERS)
    target_compile_options(gateway_build_options INTERFACE
        -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
    target_link_options(gateway_build_options INTERFACE -fsanitize=address,undefined)
endif()

# Some distributions install only the single-header JSON library without a
# CMake package file. Support that layout while still preferring the package.
if(NOT nlohmann_json_FOUND)
    find_path(NLOHMANN_JSON_INCLUDE_DIR NAMES nlohmann/json.hpp)
    if(NOT NLOHMANN_JSON_INCLUDE_DIR)
        message(FATAL_ERROR "nlohmann/json.hpp was not found. Install nlohmann-json3-dev.")
    endif()
    add_library(nlohmann_json_header_only INTERFACE)
    target_include_directories(nlohmann_json_header_only INTERFACE
        "${NLOHMANN_JSON_INCLUDE_DIR}"
    )
    add_library(nlohmann_json::nlohmann_json ALIAS nlohmann_json_header_only)
endif()

add_executable(iot_gateway
    src/main.cpp
    src/app/SerialInputLoop.cpp
    src/config/Config.cpp
    src/database/Database.cpp
    src/database/StorageWriter.cpp
    src/http/HttpServer.cpp
    src/http/StatusApi.cpp
    src/protocol/LineFramer.cpp
    src/protocol/RecordParser.cpp
    src/sensor/IioSampler.cpp
    src/serial/SerialPort.cpp
    src/utils/Logger.cpp
)

target_include_directories(iot_gateway PRIVATE include)

target_link_libraries(iot_gateway PRIVATE
    gateway_build_options
    Threads::Threads
    SQLite::SQLite3
    nlohmann_json::nlohmann_json
)

set(GATEWAY_DEPLOY_DIR share/embedded-linux-iot-gateway/deploy)
install(TARGETS iot_gateway RUNTIME DESTINATION bin)
install(FILES deploy/gateway.json deploy/iot-gateway.service DESTINATION ${GATEWAY_DEPLOY_DIR})
install(PROGRAMS deploy/install-systemd.sh DESTINATION ${GATEWAY_DEPLOY_DIR})
install(FILES docs/board-deployment.md docs/http-api.md docs/iio-temperature.md
        DESTINATION share/embedded-linux-iot-gateway/docs)

set(CPACK_GENERATOR TGZ)
set(CPACK_PACKAGE_CHECKSUM SHA256)
set(CPACK_PACKAGE_FILE_NAME "linux-iot-gateway-${PROJECT_VERSION}-linux-${CMAKE_SYSTEM_PROCESSOR}")
include(CPack)

add_executable(pty_sender tools/pty_sender.cpp)
target_include_directories(pty_sender PRIVATE include)
target_link_libraries(pty_sender PRIVATE gateway_build_options Threads::Threads)

include(CTest)

if(BUILD_TESTING)
    find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
    add_executable(test_config
        tests/test_config.cpp
        src/config/Config.cpp
    )
    target_include_directories(test_config PRIVATE include)
    target_link_libraries(test_config PRIVATE gateway_build_options nlohmann_json::nlohmann_json)

    add_test(NAME config_load COMMAND test_config)
    add_test(NAME gateway_help COMMAND iot_gateway --help)
    set_tests_properties(gateway_help PROPERTIES PASS_REGULAR_EXPRESSION "Usage:")

    add_executable(test_protocol
    tests/test_protocol.cpp
    src/protocol/LineFramer.cpp
    src/protocol/RecordParser.cpp
    )
    target_include_directories(test_protocol PRIVATE include)
    target_link_libraries(test_protocol PRIVATE gateway_build_options nlohmann_json::nlohmann_json)

    add_test(NAME protocol_tests COMMAND test_protocol)
    foreach(scenario cli pty shutdown storage reconnect http iio)
        add_test(NAME gateway_${scenario}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gateway.py"
                    "${scenario}" "$<TARGET_FILE:iot_gateway>"
                    "${CMAKE_CURRENT_SOURCE_DIR}/config/gateway.json")
        set_tests_properties(gateway_${scenario} PROPERTIES TIMEOUT 25)
    endforeach()
    add_test(NAME gateway_deployment
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_deployment.py"
                "${CMAKE_COMMAND}" "${CMAKE_CURRENT_BINARY_DIR}" "$<CONFIG>")
    set_tests_properties(gateway_deployment PROPERTIES TIMEOUT 35)
    foreach(scenario fragmented capacity streaming_shutdown crash_restart)
        add_test(NAME fault_${scenario}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_fault_matrix.py"
                    "${scenario}" "$<TARGET_FILE:iot_gateway>"
                    "${CMAKE_CURRENT_SOURCE_DIR}/config/gateway.json")
        set_tests_properties(fault_${scenario} PROPERTIES TIMEOUT 25 LABELS fault)
    endforeach()
endif()
