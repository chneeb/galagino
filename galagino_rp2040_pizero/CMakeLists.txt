cmake_minimum_required(VERSION 3.13)

# Galagino for the Waveshare RP2040-PiZero (HDMI from PIO).
# Step 1: dvitest, the PIO DVI driver alone (../galagino_pico_common/pio_dvi)
# with a test picture and a tone over HDMI.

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
