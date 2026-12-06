cmake_minimum_required(VERSION 3.13)

# Galagino for a Pico 2 with DVI/HDMI on the HSTX pins.
#
#   cmake -S . -B build-dvi    -G Ninja -DGALAGINO_BOARD=dvi    && ninja -C build-dvi
#   cmake -S . -B build-olimex -G Ninja -DGALAGINO_BOARD=olimex && ninja -C build-olimex
#
# Boards (board.h):
#   dvi     Pico 2 with an HDMI connector on GPIO 12-19 (pico-snes',
#           pico-scumm's and PicoGameDos' DVI board)
#   olimex  Pico 2 on an Olimex RP2040-PICO-PC (HDMI lanes D1/D2 swapped)
#
# Builds the unchanged emulation sources from ../galagino, the shared
# RP2350 code from ../galagino_pico_common and an HSTX platform layer
# (lcd.c, hdmi.c from PicoGameDos).

set(PICO_BOARD pico2 CACHE STRING "Board type")
set(PICO_PLATFORM rp2350 CACHE STRING "Platform")

include(pico_sdk_import.cmake)

project(galagino_dvi C CXX ASM)
set(CMAKE_C_STANDARD 11)

pico_sdk_init()

set(GALAGINO_BOARD "dvi" CACHE STRING "Board: dvi or olimex")
set_property(CACHE GALAGINO_BOARD PROPERTY STRINGS dvi olimex)
if(GALAGINO_BOARD STREQUAL "dvi")
  set(FIRMWARE galagino_dvi)
  set(BOARD_DEFINES DVI_BOARD_OLIMEX=0)
elseif(GALAGINO_BOARD STREQUAL "olimex")
  set(FIRMWARE galagino_olimex)
  set(BOARD_DEFINES DVI_BOARD_OLIMEX=1)
else()
  message(FATAL_ERROR "GALAGINO_BOARD must be dvi or olimex")
endif()

# HSTX needs 126 MHz: clk_sys / 2 at 252, or from the USB PLL at a multiple
# of 48 MHz (lcd.c). 288 at 1.20 V leaves Digdug room at 60 Hz (the PiZero
# needs 16.8 ms of a 16.7 ms frame at 252); 384 at 1.35 V is what
# PicoGameDos runs on both boards.
set(GALAGINO_SYS_CLK_MHZ "288" CACHE STRING "System clock in MHz: 252, or a multiple of 48 (288, 336, 384)")
set(GALAGINO_VREG "" CACHE STRING "Core voltage override (vreg.h name, e.g. VREG_VOLTAGE_1_30); empty: 1.35 V from 384 MHz, 1.30 above 300, else 1.20")
option(DVI_HDMI_AUDIO "HDMI audio (OFF: plain DVI, silent)" ON)

set(GALAGINO ${CMAKE_CURRENT_LIST_DIR}/../galagino)
set(COMMON ${CMAKE_CURRENT_LIST_DIR}/../galagino_pico_common)

# emulation.c calls a few Arduino/FreeRTOS functions; map them to the SDK.
set_source_files_properties(${GALAGINO}/emulation.c PROPERTIES
    COMPILE_OPTIONS "-include;${COMMON}/esp32_compat.h"
)

add_executable(${FIRMWARE}
    main.c
    lcd.c
    hdmi.c
    ${COMMON}/usb_host/usb_input.c
    ${COMMON}/usb_host/hidparser/hidparser.c
    ${COMMON}/galagino_core.c
    ${GALAGINO}/Z80.c
    ${GALAGINO}/i8048.c
    ${GALAGINO}/emulation.c
)

target_include_directories(${FIRMWARE} PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}
    ${COMMON}
    ${COMMON}/usb_host   # tusb_config.h: not on the PicoCalc's path (its USB is a stdio device)
    ${GALAGINO}
)

# dvi_config.h defines _CONFIG_H_, which turns the CYD config.h in
# ../galagino into a no-op wherever it is included.
target_compile_options(${FIRMWARE} PRIVATE
    -include ${CMAKE_CURRENT_LIST_DIR}/dvi_config.h
    -O2
)

target_compile_definitions(${FIRMWARE} PRIVATE
    ${BOARD_DEFINES}
    GALAGINO_SYS_CLK_MHZ=${GALAGINO_SYS_CLK_MHZ}
    CFG_TUSB_CONFIG_FILE="tusb_config.h"
)
if(GALAGINO_VREG)
  target_compile_definitions(${FIRMWARE} PRIVATE GALAGINO_VREG=${GALAGINO_VREG})
endif()
if(NOT DVI_HDMI_AUDIO)
  target_compile_definitions(${FIRMWARE} PRIVATE DVI_HDMI_AUDIO=0)
endif()

# Core 1 runs lcd.c's scan-out and main.c's line function from RAM: keep
# GCC from turning their loops into memset/memcpy calls, which are in flash.
set_source_files_properties(main.c lcd.c hdmi.c PROPERTIES
    COMPILE_OPTIONS "-fno-tree-loop-distribute-patterns"
)

target_link_libraries(${FIRMWARE} PRIVATE
    pico_stdlib
    pico_multicore
    hardware_dma
    hardware_clocks
    hardware_pll
    hardware_vreg
    hardware_flash
    hardware_watchdog
    pico_rand
    tinyusb_host
)

# The Pico's USB port is the gamepad host, so stdio goes to UART0 (TX GP0).
pico_enable_stdio_usb(${FIRMWARE} 0)
pico_enable_stdio_uart(${FIRMWARE} 1)

pico_add_extra_outputs(${FIRMWARE})
