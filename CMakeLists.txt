cmake_minimum_required(VERSION 3.25)
project(ytsteer VERSION 0.1.0 LANGUAGES CXX)

set(YTSTEER_VERSION "${PROJECT_VERSION}" CACHE STRING "Version reported by ytsteer")
find_package(CURL REQUIRED)
find_package(Threads REQUIRED)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

function(ytsteer_enable_warnings target)
    target_compile_options(${target} PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Werror
        -Wshadow
        -Wconversion
        -Wsign-conversion
        -Wnull-dereference
        -Wformat=2
    )
endfunction()

add_library(ytsteer_lib STATIC
    src/core.cpp
    src/state.cpp
    src/net.cpp
    src/frontend.cpp
    src/engine.cpp
    src/commands.cpp
)
target_include_directories(ytsteer_lib PUBLIC src)
target_compile_definitions(ytsteer_lib PRIVATE YTSTEER_VERSION="${YTSTEER_VERSION}")
ytsteer_enable_warnings(ytsteer_lib)
target_link_libraries(ytsteer_lib PUBLIC CURL::libcurl Threads::Threads)

add_executable(ytsteer src/main.cpp)
target_link_libraries(ytsteer PRIVATE ytsteer_lib)

enable_testing()
add_test(NAME ytsteer_version COMMAND ytsteer --version)

add_executable(unit_tests tests/unit_tests.cpp)
target_link_libraries(unit_tests PRIVATE ytsteer_lib)
ytsteer_enable_warnings(unit_tests)
add_test(NAME unit_tests COMMAND unit_tests)

add_executable(integration_tests tests/integration_tests.cpp)
target_link_libraries(integration_tests PRIVATE ytsteer_lib)
target_compile_definitions(integration_tests PRIVATE YTSTEER_BIN="$<TARGET_FILE:ytsteer>")
ytsteer_enable_warnings(integration_tests)
add_test(NAME integration_tests COMMAND integration_tests)
