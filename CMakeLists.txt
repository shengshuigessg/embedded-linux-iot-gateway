cmake_minimum_required(VERSION 3.16)

project(embedded_linux_iot_gateway VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)
find_package(SQLite3 REQUIRED)
find_package(nlohmann_json 3.2 QUIET)

# Some distributions install only the single-header JSON library without a
# CMake package file. Support that layout while still preferring the package.
if(NOT nlohmann_json_FOUND)
    find_path(NLOHMANN_JSON_INCLUDE_DIR NAMES nlohmann/json.hpp REQUIRED)
    add_library(nlohmann_json_header_only INTERFACE)
    target_include_directories(nlohmann_json_header_only INTERFACE
        "${NLOHMANN_JSON_INCLUDE_DIR}"
    )
    add_library(nlohmann_json::nlohmann_json ALIAS nlohmann_json_header_only)
endif()

add_executable(iot_gateway
    src/main.cpp
    src/config/Config.cpp
    src/database/Database.cpp
    src/utils/Logger.cpp
)

target_include_directories(iot_gateway PRIVATE include)

target_link_libraries(iot_gateway PRIVATE
    Threads::Threads
    SQLite::SQLite3
    nlohmann_json::nlohmann_json
)

if(MSVC)
    target_compile_options(iot_gateway PRIVATE /W4 /permissive-)
else()
    target_compile_options(iot_gateway PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)

if(BUILD_TESTING)
    add_executable(test_config
        tests/test_config.cpp
        src/config/Config.cpp
    )
    target_include_directories(test_config PRIVATE include)
    target_link_libraries(test_config PRIVATE nlohmann_json::nlohmann_json)

    add_test(NAME config_load COMMAND test_config)
    add_test(NAME gateway_help COMMAND iot_gateway --help)
    set_tests_properties(gateway_help PROPERTIES PASS_REGULAR_EXPRESSION "Usage:")

    add_executable(test_protocol
    tests/test_protocol.cpp
    src/protocol/LineFramer.cpp
    src/protocol/RecordParser.cpp
    )
    target_include_directories(test_protocol PRIVATE include)
    target_link_libraries(test_protocol PRIVATE nlohmann_json::nlohmann_json)

    add_test(NAME protocol_tests COMMAND test_protocol)
    
endif()