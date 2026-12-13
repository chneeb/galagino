cmake_minimum_required(VERSION 3.13)

# Headless Galagino benchmark: emulation, drawing, 8-bit conversion and
# sound per frame for all six machines at several system clocks, without
# video. Decides whether an RP2040 (DVI) port is worth doing. Builds for the
# RP2040 by default; -DBENCH_RP2350=ON builds the same code for a Pico 2 to
# measure the M0+ / M33 ratio directly.

option(BENCH_RP2350 "Build for the RP2350 (pico2) instead of the RP2040" OFF)
if(BENCH_RP2350)
  set(PICO_BOARD pico2 CACHE STRING "Board type" FORCE)
  set(PICO_PLATFORM rp2350 CACHE STRING "Platform" FORCE)
  add_compile_definitions(PICO_EMBED_XIP_SETUP=1)
else()
  # generic 2 MB W25Q080 boot2: runs on any RP2040 board with Winbond-style flash
  set(PICO_BOARD pico CACHE STRING "Board type" FORCE)
endif()
# flash at clk_sys / 4 (90 MHz at 360 MHz); the default 2 would be far too fast
add_compile_definitions(PICO_FLASH_SPI_CLKDIV=4)

include(pico_sdk_import.cmake)

project(galagino_bench C CXX ASM)
set(CMAKE_C_STANDARD 11)

pico_sdk_init()

set(GALAGINO ${CMAKE_CURRENT_LIST_DIR}/../galagino)
set(COMMON ${CMAKE_CURRENT_LIST_DIR}/../galagino_pico_common)

set_source_files_properties(${GALAGINO}/emulation.c PROPERTIES
    COMPILE_OPTIONS "-include;${COMMON}/esp32_compat.h"
)

add_executable(galagino_bench
    main.c
    ${COMMON}/galagino_core.c
    ${GALAGINO}/Z80.c
    ${GALAGINO}/i8048.c
    ${GALAGINO}/emulation.c
)

target_include_directories(galagino_bench PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}
    ${COMMON}
    ${GALAGINO}
)

target_compile_options(galagino_bench PRIVATE
    -include ${CMAKE_CURRENT_LIST_DIR}/bench_config.h
    -O2
)

target_link_libraries(galagino_bench PRIVATE
    pico_stdlib
    hardware_vreg
    hardware_clocks
    hardware_watchdog
    pico_rand
)

pico_enable_stdio_usb(galagino_bench 1)
pico_enable_stdio_uart(galagino_bench 0)

pico_add_extra_outputs(galagino_bench)
