cmake_minimum_required(VERSION 3.13)
set(PICO_BOARD pico2)
include($ENV{PICO_SDK_PATH}/external/pico_sdk_import.cmake)
project(pico5644 C CXX ASM)
pico_sdk_init()

add_executable(pico5644 src/main.c src/drive.c src/ttxc.c)
target_include_directories(pico5644 PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src)
pico_generate_pio_header(pico5644 ${CMAKE_CURRENT_LIST_DIR}/src/bt656.pio)
target_link_libraries(pico5644 pico_stdlib hardware_pio hardware_dma hardware_i2c hardware_pwm hardware_watchdog hardware_flash tinyusb_device pico_unique_id)
# The firmware version: picotool, the USB descriptors and VERSION.TXT on the drive (as MAJOR.MINOR,
# MINOR always two digits: it also makes the USB device release number, 0.99 = 0x0099)
set(PICO5644_VERSION_MAJOR 0)
set(PICO5644_VERSION_MINOR 99)
set(PICO5644_VERSION "${PICO5644_VERSION_MAJOR}.${PICO5644_VERSION_MINOR}")
target_compile_definitions(pico5644 PRIVATE PICO5644_VERSION="${PICO5644_VERSION}"
    PICO5644_BCD=0x${PICO5644_VERSION_MAJOR}${PICO5644_VERSION_MINOR})
pico_set_program_version(pico5644 "${PICO5644_VERSION}")
# version.h: git version (+ -dirty / -local) and build date for VERSION.TXT, refreshed on every build
add_custom_target(pico5644_version ALL
    COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR} -DOUT=${CMAKE_CURRENT_BINARY_DIR}/version.h
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/version.cmake
    BYPRODUCTS ${CMAKE_CURRENT_BINARY_DIR}/version.h)
add_dependencies(pico5644 pico5644_version)
target_include_directories(pico5644 PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
pico_add_extra_outputs(pico5644)

# The firmware must end below the teletext index at flash offset 0x0C0000 (src/ttxc.h); the USB
# drive follows at 0x0E0000. Fail the build instead of overwriting them at run time.
add_custom_command(TARGET pico5644 POST_BUILD
    COMMAND ${CMAKE_COMMAND} -DBIN=$<TARGET_FILE_DIR:pico5644>/pico5644.bin -DLIMIT=786432
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_size.cmake)
