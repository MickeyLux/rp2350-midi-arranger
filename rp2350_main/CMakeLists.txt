cmake_minimum_required(VERSION 3.13)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(PICO_BOARD pico2 CACHE STRING "Board type")

include(pico_sdk_import.cmake)

project(arranger_rp2350_main C CXX ASM)

pico_sdk_init()

add_executable(arranger_rp2350_main
    src/main.cpp
)

option(ARRANGER_HW_BRINGUP "Build RP2350 firmware with interactive hardware bring-up diagnostics" OFF)
if (ARRANGER_HW_BRINGUP)
    target_compile_definitions(arranger_rp2350_main PRIVATE ARRANGER_HW_BRINGUP=1)
endif()

pico_set_program_name(arranger_rp2350_main "arranger_rp2350_main")
pico_set_program_version(arranger_rp2350_main "0.1.0")

target_include_directories(arranger_rp2350_main PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/src
    ${CMAKE_CURRENT_LIST_DIR}/../shared
)

target_compile_options(arranger_rp2350_main PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Wconversion
    -Wsign-conversion
    -fno-exceptions
    -fno-rtti
)

target_link_libraries(arranger_rp2350_main PRIVATE
    pico_stdlib
    pico_multicore
    hardware_uart
    hardware_spi
    hardware_dma
    hardware_flash
    hardware_timer
)

# Keep USB stdio available for debug/flashing; UART0 is strictly reserved for MIDI
pico_enable_stdio_usb(arranger_rp2350_main 1)
pico_enable_stdio_uart(arranger_rp2350_main 0)

pico_add_extra_outputs(arranger_rp2350_main)
