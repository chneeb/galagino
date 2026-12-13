cmake_minimum_required(VERSION 3.13)

# Galagino for the Waveshare RP2040-PiZero (HDMI from PIO).
#
#   galagino_rp2040_pizero          the game: USB pads/keyboards on the native
#                                   USB port, console on UART0 (GP0/GP1)
#   galagino_rp2040_pizero_console  the game with the console on USB and keys
#                                   from it (no USB pads), for testing
#   dvitest[_315|_360|_384]         the PIO DVI driver alone
#                                   (../galagino_pico_common/pio_dvi): a test
#                                   picture and a tone over HDMI
#
# GALAGINO_DVI_MODE picks the clock: 252 (standard 640x480p60), 315, 360 or
# 384 MHz (same line rate, wider blanking; some TVs may refuse those).

set(PICO_BOARD waveshare_rp2040_pizero CACHE STRING "Board type" FORCE)
# flash at clk_sys / 4 (90 MHz at 360 MHz); the board's 2 would be far too fast
add_compile_definitions(PICO_FLASH_SPI_CLKDIV=4)

include(pico_sdk_import.cmake)

project(galagino_rp2040_pizero C CXX ASM)
set(CMAKE_C_STANDARD 11)

pico_sdk_init()

set(COMMON ${CMAKE_CURRENT_LIST_DIR}/../galagino_pico_common)

add_library(pio_dvi INTERFACE)
target_sources(pio_dvi INTERFACE
    ${COMMON}/pio_dvi/pio_dvi.c
    ${COMMON}/pio_dvi/hdmi.c
    ${COMMON}/pio_dvi/pio_dvi_enc.S
)
target_include_directories(pio_dvi INTERFACE ${COMMON}/pio_dvi)
pico_generate_pio_header(pio_dvi ${COMMON}/pio_dvi/tmds.pio)
target_link_libraries(pio_dvi INTERFACE
    pico_stdlib
    pico_multicore
    hardware_dma
    hardware_pio
    hardware_pwm
    hardware_irq
    hardware_vreg
    hardware_clocks
)
# core 1's interrupts must not call into flash: keep GCC from turning their
# fill and copy loops into memset/memcpy calls
set_source_files_properties(${COMMON}/pio_dvi/pio_dvi.c ${COMMON}/pio_dvi/hdmi.c PROPERTIES
    COMPILE_OPTIONS "-fno-tree-loop-distribute-patterns"
)

# dvitest boots in the mode given by DVITEST_MODE (0..3 = 252/315/360/384 MHz);
# the console keys switch until the next power cycle. One build per clock:
# dvitest (252), dvitest_315, dvitest_360, dvitest_384.
foreach(variant IN ITEMS "dvitest;0" "dvitest_315;1" "dvitest_360;2" "dvitest_384;3")
  list(GET variant 0 name)
  list(GET variant 1 mode)
  add_executable(${name} dvitest.c)
  target_compile_definitions(${name} PRIVATE DVITEST_MODE=${mode})
  target_include_directories(${name} PRIVATE ${COMMON})
  target_compile_options(${name} PRIVATE -O2)
  target_link_libraries(${name} PRIVATE pio_dvi hardware_watchdog)
  # test build: console on the native USB port (the game uses it as USB host)
  pico_enable_stdio_usb(${name} 1)
  pico_enable_stdio_uart(${name} 0)
  pico_add_extra_outputs(${name})
endforeach()

# ─── the game ────────────────────────────────────────────────────────────

set(GALAGINO_DVI_MODE "360" CACHE STRING "System clock in MHz: 252, 315, 360 or 384")
set_property(CACHE GALAGINO_DVI_MODE PROPERTY STRINGS 252 315 360 384)
set(GALAGINO ${CMAKE_CURRENT_LIST_DIR}/../galagino)

# emulation.c calls a few Arduino/FreeRTOS functions; map them to the SDK.
set_source_files_properties(${GALAGINO}/emulation.c PROPERTIES
    COMPILE_OPTIONS "-include;${COMMON}/esp32_compat.h"
)

foreach(name galagino_rp2040_pizero galagino_rp2040_pizero_console)
  add_executable(${name}
      main.c
      convert.S
      ${COMMON}/galagino_core.c
      ${COMMON}/pads/nes_pad.c
      ${COMMON}/pads/i2c_pad.c
      ${GALAGINO}/Z80.c
      ${GALAGINO}/i8048.c
      ${GALAGINO}/emulation.c
  )
  target_include_directories(${name} PRIVATE
      ${CMAKE_CURRENT_LIST_DIR}
      ${COMMON}
      ${COMMON}/pads
      ${GALAGINO}
  )
  # rp2040_pizero_config.h defines _CONFIG_H_, which turns the CYD config.h
  # in ../galagino into a no-op wherever it is included.
  target_compile_options(${name} PRIVATE
      -include ${CMAKE_CURRENT_LIST_DIR}/rp2040_pizero_config.h
      -O2
  )
  target_compile_definitions(${name} PRIVATE GALAGINO_DVI_MODE=PIO_DVI_${GALAGINO_DVI_MODE})
  target_link_libraries(${name} PRIVATE pio_dvi pico_rand hardware_watchdog hardware_i2c)
  pico_generate_pio_header(${name} ${COMMON}/pads/nes_pad.pio)
  pico_add_extra_outputs(${name})
endforeach()

target_sources(galagino_rp2040_pizero PRIVATE
    ${COMMON}/usb_host/usb_input.c
    ${COMMON}/usb_host/hidparser/hidparser.c
)
target_include_directories(galagino_rp2040_pizero PRIVATE
    ${COMMON}/usb_host   # tusb_config.h for the host stack
)
target_compile_definitions(galagino_rp2040_pizero PRIVATE CFG_TUSB_CONFIG_FILE="tusb_config.h")
target_link_libraries(galagino_rp2040_pizero PRIVATE tinyusb_host)
pico_enable_stdio_usb(galagino_rp2040_pizero 0)
pico_enable_stdio_uart(galagino_rp2040_pizero 1)

target_compile_definitions(galagino_rp2040_pizero_console PRIVATE GALAGINO_CONSOLE=1)
pico_enable_stdio_usb(galagino_rp2040_pizero_console 1)
pico_enable_stdio_uart(galagino_rp2040_pizero_console 0)
