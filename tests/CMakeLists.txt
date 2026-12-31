cmake_minimum_required(VERSION 3.16)

project(arranger_host_tests VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

enable_testing()

add_executable(arranger_host_tests
    test_main.cpp
)

target_include_directories(arranger_host_tests PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/../shared
    ${CMAKE_CURRENT_LIST_DIR}/../rp2350_main/src
    ${CMAKE_CURRENT_LIST_DIR}/../rp2040_ui/src
)

target_compile_options(arranger_host_tests PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Wconversion
    -Wsign-conversion
    -fno-exceptions
    -fno-rtti
)

add_test(NAME arranger_host_tests COMMAND arranger_host_tests)
