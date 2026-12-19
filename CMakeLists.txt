cmake_minimum_required(VERSION 3.25)
project(ytsteer VERSION 0.1.0 LANGUAGES CXX)

find_package(Threads REQUIRED)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_executable(ytsteer src/main.cpp)
target_compile_definitions(ytsteer PRIVATE YTSTEER_VERSION="${PROJECT_VERSION}")
target_compile_options(ytsteer PRIVATE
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
target_link_libraries(ytsteer PRIVATE Threads::Threads)

enable_testing()
add_test(NAME ytsteer_version COMMAND ytsteer --version)
